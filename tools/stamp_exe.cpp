// Build tool (cmake/cef.cmake): ade-stamp <bootstrap.exe> <ade.dll> <out ade.exe>
// Copies CEF's prebuilt bootstrap.exe to ade.exe and replaces its manifest (RT_MANIFEST 1) and version info
// (RT_VERSION 1) with ade.dll's RCDATA ADE_EXE_MANIFEST and RT_VERSION 1 (src/app/gui.rc), and its icons with the
// dll's ADE_ICON group. Written next to the
// output first and renamed over it, so a running ade.exe fails the build instead of leaving a half-written file.
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

namespace {
struct Blob { const void* data; DWORD size; };
struct LangList { WORD ids[16]; int count; };
}  // namespace

static int fail(const char* what, const wchar_t* path) {
    fprintf(stderr, "ade-stamp: %s: %ls (error %lu)\n", what, path, GetLastError());
    return 1;
}

static bool find_blob(HMODULE m, const wchar_t* type, const wchar_t* name, Blob* out) {
    HRSRC r = FindResourceW(m, name, type);
    HGLOBAL g = r ? LoadResource(m, r) : nullptr;
    out->data = g ? LockResource(g) : nullptr;
    out->size = r ? SizeofResource(m, r) : 0;
    return out->data && out->size;
}

static BOOL CALLBACK add_lang(HMODULE, LPCWSTR, LPCWSTR, WORD lang, LONG_PTR p) {
    LangList* l = (LangList*)p;
    if (l->count < (int)(sizeof(l->ids) / sizeof(l->ids[0]))) l->ids[l->count++] = lang;
    return TRUE;
}

namespace {
struct NameList { LPWSTR ids[64]; int count; };
}  // namespace

static BOOL CALLBACK add_name(HMODULE, LPCWSTR, LPWSTR name, LONG_PTR p) {
    NameList* l = (NameList*)p;
    if (IS_INTRESOURCE(name) && l->count < (int)(sizeof(l->ids) / sizeof(l->ids[0]))) l->ids[l->count++] = name;
    return TRUE;
}

// Deletes every language of type/name in the exe being updated (else UpdateResource would add a second one).
static bool drop_all(HANDLE upd, HMODULE src, const wchar_t* type, const wchar_t* name) {
    LangList l = {};
    EnumResourceLanguagesW(src, type, name, add_lang, (LONG_PTR)&l);
    for (int i = 0; i < l.count; ++i)
        if (!UpdateResourceW(upd, type, name, l.ids[i], nullptr, 0)) return false;
    return true;
}

// The app icon: the dll's icon group ADE_ICON (RT_GROUP_ICON + its RT_ICON images) replaces every icon of the
// bootstrap, as group 32512 (the id the bootstrap's own icon had; Explorer shows the first group).
#pragma pack(push, 2)
struct GroupHeader { WORD reserved, type, count; };
struct GroupEntry { BYTE w, h, colors, reserved; WORD planes, bits; DWORD bytes; WORD id; };
#pragma pack(pop)

static bool replace_icons(HANDLE upd, HMODULE boot, HMODULE dll, WORD lang) {
    NameList groups = {}, icons = {};
    EnumResourceNamesW(boot, MAKEINTRESOURCEW(14), add_name, (LONG_PTR)&groups);
    EnumResourceNamesW(boot, MAKEINTRESOURCEW(3), add_name, (LONG_PTR)&icons);
    for (int i = 0; i < groups.count; ++i)
        if (!drop_all(upd, boot, MAKEINTRESOURCEW(14), groups.ids[i])) return false;
    for (int i = 0; i < icons.count; ++i)
        if (!drop_all(upd, boot, MAKEINTRESOURCEW(3), icons.ids[i])) return false;
    Blob group;
    if (!find_blob(dll, MAKEINTRESOURCEW(14), L"ADE_ICON", &group) || group.size < sizeof(GroupHeader)) return false;
    const GroupHeader* gh = (const GroupHeader*)group.data;
    if (group.size < sizeof(GroupHeader) + gh->count * sizeof(GroupEntry)) return false;
    const GroupEntry* e = (const GroupEntry*)(gh + 1);
    for (WORD i = 0; i < gh->count; ++i) {
        Blob img;
        if (!find_blob(dll, MAKEINTRESOURCEW(3), MAKEINTRESOURCEW(e[i].id), &img)) return false;
        if (!UpdateResourceW(upd, MAKEINTRESOURCEW(3), MAKEINTRESOURCEW(e[i].id), lang, (void*)img.data, img.size)) return false;
    }
    return UpdateResourceW(upd, MAKEINTRESOURCEW(14), MAKEINTRESOURCEW(32512), lang, (void*)group.data, group.size) != FALSE;
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 4) {
        fprintf(stderr, "usage: ade-stamp <bootstrap.exe> <ade.dll> <out.exe>\n");
        return 2;
    }
    const wchar_t* boot = argv[1];
    const wchar_t* dll = argv[2];
    const wchar_t* out = argv[3];
    wchar_t tmp[MAX_PATH];
    if (_snwprintf_s(tmp, MAX_PATH, _TRUNCATE, L"%s.stamp.tmp", out) < 0) return fail("path too long", out);

    HMODULE res = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!res) return fail("can't open", dll);
    Blob manifest, version;
    if (!find_blob(res, MAKEINTRESOURCEW(10), L"ADE_EXE_MANIFEST", &manifest)) return fail("no RCDATA ADE_EXE_MANIFEST in", dll);
    if (!find_blob(res, MAKEINTRESOURCEW(16), MAKEINTRESOURCEW(1), &version)) return fail("no VERSIONINFO in", dll);

    if (!CopyFileW(boot, tmp, FALSE)) return fail("can't copy to", tmp);
    HMODULE src = LoadLibraryExW(boot, nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!src) return fail("can't open", boot);
    HANDLE upd = BeginUpdateResourceW(tmp, FALSE);
    if (!upd) return fail("can't update", tmp);
    const WORD en_us = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
    const bool ok = drop_all(upd, src, MAKEINTRESOURCEW(24), MAKEINTRESOURCEW(1)) &&
                    drop_all(upd, src, MAKEINTRESOURCEW(16), MAKEINTRESOURCEW(1)) &&
                    UpdateResourceW(upd, MAKEINTRESOURCEW(24), MAKEINTRESOURCEW(1), en_us, (void*)manifest.data, manifest.size) &&
                    UpdateResourceW(upd, MAKEINTRESOURCEW(16), MAKEINTRESOURCEW(1), en_us, (void*)version.data, version.size) &&
                    replace_icons(upd, src, res, en_us);
    if (!EndUpdateResourceW(upd, ok ? FALSE : TRUE) || !ok) {
        DeleteFileW(tmp);
        return fail("updating resources failed for", tmp);
    }
    FreeLibrary(src);
    FreeLibrary(res);
    if (!MoveFileExW(tmp, out, MOVEFILE_REPLACE_EXISTING)) {
        const DWORD e = GetLastError();
        DeleteFileW(tmp);
        SetLastError(e);
        return fail("can't replace (is ade.exe running?)", out);
    }
    return 0;
}
