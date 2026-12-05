// Folder / file picker on a worker STA thread (app/folder_pick.h).
#include "app/folder_pick.h"
#include "app/app.h"
#include "app/panel.h"
#include "zc/str.h"
#include <windows.h>
#include <shobjidl.h>
#include <atomic>
#include <string.h>

namespace {
struct PickSlot {
    std::atomic<u8> state;          // PickResult (PICK_PENDING while the dialog is open)
    u32 ticket;                     // 0 = idle
    u8 kind;
    wchar_t title[256];
    wchar_t initial[1024];
    wchar_t result[16384];         // PICK_FILES: paths joined by '\n'
    void (*done)(void*, const char*);
    void* user;
};
}  // namespace

static PickSlot s_pick;
static u32 s_next_ticket = 1;

static bool run_dialog(PickSlot* p) {
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    DWORD opts = 0;
    d->GetOptions(&opts);
    opts |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
    if (p->kind == PICK_FOLDER) opts |= FOS_PICKFOLDERS;
    else opts |= FOS_FILEMUSTEXIST;
    if (p->kind == PICK_FILES) opts |= FOS_ALLOWMULTISELECT;
    d->SetOptions(opts);
    if (p->kind == PICK_EXE) {
        const COMDLG_FILTERSPEC filters[] = { { L"Programs", L"*.exe" }, { L"All files", L"*.*" } };
        d->SetFileTypes(2, filters);
    }
    if (p->title[0]) d->SetTitle(p->title);
    if (p->initial[0]) {
        IShellItem* folder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(p->initial, nullptr, IID_PPV_ARGS(&folder)))) {
            d->SetFolder(folder);
            folder->Release();
        }
    }
    bool ok = false;
    IShellItem* item = nullptr;
    IShellItemArray* items = nullptr;
    if (p->kind == PICK_FILES) {
        if (SUCCEEDED(d->Show((HWND)app_hwnd())) && SUCCEEDED(d->GetResults(&items))) {
            DWORD n = 0;
            items->GetCount(&n);
            u32 len = 0;
            for (DWORD i = 0; i < n; ++i) {
                if (FAILED(items->GetItemAt(i, &item))) continue;
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    const u32 pl = (u32)wcslen(path);
                    if (len + pl + 2 <= ARRAY_COUNT(p->result)) {       // a path that doesn't fit is left out
                        if (len) p->result[len++] = L'\n';
                        memcpy(p->result + len, path, pl * sizeof(wchar_t));
                        len += pl;
                        p->result[len] = 0;
                    }
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            items->Release();
            ok = len > 0;
        }
        d->Release();
        return ok;
    }
    if (SUCCEEDED(d->Show((HWND)app_hwnd())) && SUCCEEDED(d->GetResult(&item))) {
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            ok = wcslen(path) < ARRAY_COUNT(p->result);
            if (ok) wcscpy_s(p->result, path);
            CoTaskMemFree(path);
        }
        item->Release();
    }
    d->Release();
    return ok;
}

static DWORD WINAPI pick_thread(void*) {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool ok = run_dialog(&s_pick);
    if (SUCCEEDED(co)) CoUninitialize();
    s_pick.state.store(ok ? PICK_DONE : PICK_NONE);
    app_wake();
    return 0;
}

bool folder_pick_busy() { return s_pick.ticket != 0; }

u32 folder_pick_start(const char* title, const char* initial_dir, u8 kind) {
    if (s_pick.ticket) return 0;
    s_pick.kind = kind;
    s_pick.done = nullptr;
    s_pick.user = nullptr;
    s_pick.result[0] = 0;
    if (!wide_from_utf8_trunc(s_pick.title, ARRAY_COUNT(s_pick.title), title ? title : "")) s_pick.title[0] = 0;
    if (!wide_from_utf8_trunc(s_pick.initial, ARRAY_COUNT(s_pick.initial), initial_dir ? initial_dir : "")) s_pick.initial[0] = 0;
    s_pick.state.store(PICK_PENDING);
    HANDLE t = CreateThread(nullptr, 0, pick_thread, nullptr, 0, nullptr);
    if (!t) return 0;
    CloseHandle(t);
    s_pick.ticket = s_next_ticket++;
    if (!s_next_ticket) s_next_ticket = 1;
    return s_pick.ticket;
}

u8 folder_pick_poll(u32 ticket, char* out, u32 cap) {
    if (cap) out[0] = 0;
    if (!ticket || ticket != s_pick.ticket) return PICK_NONE;
    const u8 st = s_pick.state.load();
    if (st == PICK_PENDING) return PICK_PENDING;
    s_pick.ticket = 0;
    if (st == PICK_DONE && utf8_from_wide_trunc(out, cap, s_pick.result)) return PICK_DONE;
    return PICK_NONE;
}

bool folder_pick(const char* title, const char* initial_dir, void (*done)(void* user, const char* path), void* user, u8 kind) {
    if (!folder_pick_start(title, initial_dir, kind)) return false;
    s_pick.done = done;
    s_pick.user = user;
    return true;
}

// Delivers callback-form results.
APP_HOOK(folder_pick_frame, HOOK_FRAME) {
    if (!s_pick.ticket || !s_pick.done || s_pick.state.load() == PICK_PENDING) return;
    void (*done)(void*, const char*) = s_pick.done;
    void* user = s_pick.user;
    static char path[ARRAY_COUNT(s_pick.result) * 3];      // UTF-8 of the result
    if (folder_pick_poll(s_pick.ticket, path, sizeof(path)) == PICK_DONE) done(user, path);
}
