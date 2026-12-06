// Composer attachments (app/chat_internal.h): the pending files of the next message, filled by the file picker,
// paste (files copied in Explorer, images, long text) and files dropped on the window. Loading is agent/attach.h;
// images WIC can decode are downscaled / re-encoded here when they are over the providers' size limit.
#include "agent/attach.h"
#include "agent/fsutil.h"
#include "app/app.h"
#include "app/chat_internal.h"
#include "zc/clipboard.h"
#include "zc/dialogs.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "imgui_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <shellapi.h>
#include <wincodec.h>

static AttachFile s_atts[CHAT_ATT_MAX];
static u32 s_att_count;
static u32 s_paste_seq;             // "Pasted text 3.txt"
static ImGuiID s_paste_target;

u32 chat_att_count() { return s_att_count; }
AttachFile* chat_att_list() { return s_atts; }

void chat_att_remove(u32 i) {
    if (i >= s_att_count) return;
    attach_free(&s_atts[i]);
    memmove(&s_atts[i], &s_atts[i + 1], sizeof(AttachFile) * (s_att_count - i - 1));
    --s_att_count;
    s_atts[s_att_count] = {};
}

void chat_att_swap(AttachFile* other, u32* other_count) {
    for (u32 i = 0; i < CHAT_ATT_MAX; ++i) {
        const AttachFile t = s_atts[i];
        s_atts[i] = other[i];
        other[i] = t;
    }
    const u32 n = s_att_count;
    s_att_count = *other_count;
    *other_count = n;
}

void chat_att_forget() {
    for (u32 i = 0; i < s_att_count; ++i) s_atts[i] = {};
    s_att_count = 0;
}

void chat_att_restore(AttachFile* list, u32 count) {
    if (!list || !count) return;
    for (u32 i = 0; i < count; ++i) {
        if (s_att_count < CHAT_ATT_MAX) s_atts[s_att_count++] = list[i];
        else attach_free(&list[i]);
        list[i] = {};
    }
    chat_composer_focus();
}

static void flash_error(const char* msg) {
    sessui_flash(msg, true);
    app_wake();
}

// A free slot (zeroed), or null with a message when full.
static AttachFile* next_slot() {
    if (s_att_count < CHAT_ATT_MAX) return &s_atts[s_att_count];
    char msg[96];
    snprintf(msg, sizeof(msg), "At most %u attachments per message.", CHAT_ATT_MAX);
    flash_error(msg);
    return nullptr;
}

static void commit_slot() {
    ++s_att_count;
    chat_composer_focus();
    app_wake();
}

// ---- images through WIC: re-encode smaller when over the limit ---------------------------------------------

namespace {
struct Wic {
    IWICImagingFactory* f;
};
}  // namespace

static bool wic_open(Wic* w) {
    w->f = nullptr;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&w->f)));
}
static void wic_close(Wic* w) {
    if (w->f) w->f->Release();
    w->f = nullptr;
}

// Encodes src (scaled so its long edge is at most max_edge, 0 = as is) as PNG or JPEG into out.
static bool wic_encode(Wic* w, IWICBitmapSource* src, u32 max_edge, bool jpeg, Vec<char>* out) {
    out->count = 0;
    UINT sw = 0, sh = 0;
    if (FAILED(src->GetSize(&sw, &sh)) || !sw || !sh) return false;
    IWICBitmapSource* use = src;
    IWICBitmapScaler* scaler = nullptr;
    if (max_edge && (sw > max_edge || sh > max_edge)) {
        const f64 k = (f64)max_edge / (f64)(sw > sh ? sw : sh);
        UINT nw = (UINT)(sw * k + 0.5), nh = (UINT)(sh * k + 0.5);
        if (!nw) nw = 1;
        if (!nh) nh = 1;
        if (FAILED(w->f->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(src, nw, nh, WICBitmapInterpolationModeFant))) {
            if (scaler) scaler->Release();
            return false;
        }
        use = scaler;
        sw = nw;
        sh = nh;
    }
    IStream* st = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &st)) &&
              SUCCEEDED(w->f->CreateEncoder(jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
              SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(sw, sh));
    if (ok) {
        WICPixelFormatGUID fmt = jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
        ok = SUCCEEDED(frame->SetPixelFormat(&fmt));
        IWICFormatConverter* conv = nullptr;      // WriteSource wants the frame's format
        if (ok && SUCCEEDED(w->f->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(use, fmt, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            ok = SUCCEEDED(frame->WriteSource(conv, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
        else
            ok = false;
        if (conv) conv->Release();
    }
    if (ok) {
        STATSTG ss = {};
        HGLOBAL h = nullptr;
        ok = SUCCEEDED(st->Stat(&ss, STATFLAG_NONAME)) && ss.cbSize.QuadPart <= MEDIA_PDF_MAX && SUCCEEDED(GetHGlobalFromStream(st, &h));
        const void* bytes = ok ? GlobalLock(h) : nullptr;
        ok = bytes && vec_reserve(out, (u32)ss.cbSize.QuadPart + 1);
        if (ok) {
            memcpy(out->data, bytes, (size_t)ss.cbSize.QuadPart);
            out->count = (u32)ss.cbSize.QuadPart;
        }
        if (bytes) GlobalUnlock(h);
    }
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (st) st->Release();
    if (scaler) scaler->Release();
    return ok;
}

// Smallest acceptable encoding: as is, then smaller PNG / JPEG (photos), until it fits MEDIA_IMAGE_MAX.
static bool wic_fit(Wic* w, IWICBitmapSource* src, Vec<char>* out, bool* jpeg) {
    static const struct { u32 edge; bool jpeg; } STEPS[] = { { 7680, false }, { 2048, false }, { 2048, true }, { 1568, true }, { 1024, true } };
    for (u32 i = 0; i < ARRAY_COUNT(STEPS); ++i)
        if (wic_encode(w, src, STEPS[i].edge, STEPS[i].jpeg, out) && out->count <= MEDIA_IMAGE_MAX) {
            *jpeg = STEPS[i].jpeg;
            return true;
        }
    return false;
}

static bool add_encoded(const char* name, const Vec<char>* bytes) {
    AttachFile* a = next_slot();
    if (!a) return false;
    char err[256];
    if (!attach_media(name, bytes->data, bytes->count, a, err, sizeof(err))) {
        flash_error(err);
        return false;
    }
    commit_slot();
    return true;
}

// An image file over the limit: decoded and re-encoded smaller into out. Any thread: COM is initialized for the call
// when the thread hasn't done it (a thread already in another apartment keeps it).
static bool load_large_image(const char* path, const char* name, AttachFile* out, char* err, u32 cap) {
    wchar_t wpath[1024];
    if (!wide_from_utf8_trunc(wpath, ARRAY_COUNT(wpath), path)) return false;
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Wic w;
    Vec<char> bytes = {};
    bool jpeg = false, ok = false;
    if (wic_open(&w)) {
        IWICBitmapDecoder* dec = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        ok = SUCCEEDED(w.f->CreateDecoderFromFilename(wpath, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
             SUCCEEDED(dec->GetFrame(0, &frame)) && wic_fit(&w, frame, &bytes, &jpeg);
        if (frame) frame->Release();
        if (dec) dec->Release();
        wic_close(&w);
    }
    if (SUCCEEDED(co)) CoUninitialize();
    if (ok) {
        char shown[160];        // "photo.jpg" stays; a PNG re-encoded as JPEG says so
        snprintf(shown, sizeof(shown), "%s%s", name, jpeg && !strstr(name, ".jp") ? " (as JPEG)" : "");
        ok = attach_media(shown, bytes.data, bytes.count, out, err, cap);
    }
    vec_free(&bytes);
    return ok;
}

// ---- files -----------------------------------------------------------------------------------------------

bool chat_att_load(const char* path, AttachFile* out, char* err, u32 cap) {
    if (cap) err[0] = 0;
    const u8 r = attach_load(path, out, err, cap);
    if (r == ATTL_OK) return true;
    if (r != ATTL_IMAGE_TOO_LARGE) return false;
    const char* name = path;
    for (const char* p = path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    char why[256];
    return load_large_image(path, name, out, why, sizeof(why));     // on failure err keeps attach_load's reason
}

bool chat_att_add_path(const char* path) {
    AttachFile* a = next_slot();
    if (!a) return false;
    char err[256] = "";
    if (chat_att_load(path, a, err, sizeof(err))) {
        commit_slot();
        return true;
    }
    flash_error(err[0] ? err : "Couldn't attach the file.");
    return false;
}

bool chat_attach_path(const char* path) { return chat_att_add_path(path); }

static void on_picked(void*, const char* paths) {
    // '\n'-separated (PICK_FILES)
    char one[1024 * 3];
    for (const char* p = paths; *p;) {
        const char* e = strchr(p, '\n');
        const u32 n = e ? (u32)(e - p) : (u32)strlen(p);
        if (n && n < sizeof(one)) {
            memcpy(one, p, n);
            one[n] = 0;
            if (!chat_att_add_path(one)) break;
        }
        p += n + (e ? 1 : 0);
    }
}

void chat_att_pick() {
    if (!folder_pick("Attach files", nullptr, on_picked, nullptr, PICK_FILES)) flash_error("Another file dialog is open.");
}

static void add_hdrop(HDROP h) {
    const UINT n = DragQueryFileW(h, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < n; ++i) {
        wchar_t w[1024];
        char path[1024 * 3];
        if (DragQueryFileW(h, i, nullptr, 0) >= ARRAY_COUNT(w) || !DragQueryFileW(h, i, w, ARRAY_COUNT(w))) continue;
        if (utf8_from_wide_trunc(path, sizeof(path), w) && !chat_att_add_path(path)) break;
    }
}

// Files dropped anywhere on the main window attach to the composer.
APP_MSG_HOOK(chat_attach_drop) {
    const MSG* m = (const MSG*)msg;
    if (m->message != WM_DROPFILES || m->hwnd != (HWND)app_hwnd()) return false;
    add_hdrop((HDROP)m->wParam);
    DragFinish((HDROP)m->wParam);
    SetForegroundWindow(m->hwnd);
    return true;
}

// ---- paste -------------------------------------------------------------------------------------------------

// Copies of what the clipboard holds that we may attach; taken while it is open, used after it is closed.
namespace {
struct ClipGrab {
    Vec<wchar_t> files;         // CF_HDROP paths, NUL-separated
    Vec<char> png;              // "PNG" format bytes
    Vec<char> encoded;          // CF_BITMAP encoded (PNG / JPEG)
    bool encoded_jpeg;
    Vec<char> text;             // CF_UNICODETEXT as UTF-8
    bool has_text, has_image;
};
}  // namespace

static void grab_files(ClipGrab* g) {
    HDROP h = (HDROP)GetClipboardData(CF_HDROP);
    const UINT n = h ? DragQueryFileW(h, 0xFFFFFFFF, nullptr, 0) : 0;
    for (UINT i = 0; i < n && i < CHAT_ATT_MAX; ++i) {
        wchar_t w[1024];
        if (DragQueryFileW(h, i, nullptr, 0) >= ARRAY_COUNT(w) || !DragQueryFileW(h, i, w, ARRAY_COUNT(w))) continue;
        vec_append(&g->files, w, (u32)wcslen(w) + 1);
    }
}

static void grab_text(ClipGrab* g) {
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const wchar_t* w = h ? (const wchar_t*)GlobalLock(h) : nullptr;
    if (!w) return;
    size_t wl = wcsnlen(w, GlobalSize(h) / sizeof(wchar_t));
    if (wl > 8 * MiB) wl = 8 * MiB;
    const int n = wl ? WideCharToMultiByte(CP_UTF8, 0, w, (int)wl, nullptr, 0, nullptr, nullptr) : 0;
    if (n > 0 && vec_reserve(&g->text, (u32)n + 1)) {
        WideCharToMultiByte(CP_UTF8, 0, w, (int)wl, g->text.data, n, nullptr, nullptr);
        g->text.count = (u32)n;
        g->text.data[n] = 0;
    }
    GlobalUnlock(h);
}

static void grab_image(ClipGrab* g) {
    const UINT png_fmt = RegisterClipboardFormatW(L"PNG");
    if (png_fmt && IsClipboardFormatAvailable(png_fmt)) {
        HANDLE h = GetClipboardData(png_fmt);
        const SIZE_T n = h ? GlobalSize(h) : 0;
        const void* b = n && n <= MEDIA_PDF_MAX ? GlobalLock(h) : nullptr;
        if (b) {
            vec_append(&g->png, (const char*)b, (u32)n);
            GlobalUnlock(h);
        }
        if (g->png.count && g->png.count <= MEDIA_IMAGE_MAX) return;
        g->png.count = 0;           // too large: re-encode the bitmap below
    }
    HBITMAP bmp = IsClipboardFormatAvailable(CF_BITMAP) ? (HBITMAP)GetClipboardData(CF_BITMAP) : nullptr;
    if (!bmp) return;
    Wic w;
    if (!wic_open(&w)) return;
    IWICBitmap* src = nullptr;
    if (SUCCEEDED(w.f->CreateBitmapFromHBITMAP(bmp, nullptr, WICBitmapIgnoreAlpha, &src)) && !wic_fit(&w, src, &g->encoded, &g->encoded_jpeg))
        g->encoded.count = 0;
    if (src) src->Release();
    wic_close(&w);
}

static void grab_free(ClipGrab* g) {
    vec_free(&g->files);
    vec_free(&g->png);
    vec_free(&g->encoded);
    vec_free(&g->text);
}

// True when the clipboard became attachments (the text paste is then skipped).
static bool paste_attachments() {
    if (!open_clipboard(app_hwnd())) return false;
    ClipGrab g = {};
    g.has_text = IsClipboardFormatAvailable(CF_UNICODETEXT);
    g.has_image = IsClipboardFormatAvailable(CF_BITMAP) || IsClipboardFormatAvailable(CF_DIB);
    if (IsClipboardFormatAvailable(CF_HDROP)) grab_files(&g);
    else if (g.has_text) grab_text(&g);         // apps that put text + a picture (Office): the text wins
    else if (g.has_image) grab_image(&g);
    CloseClipboard();

    bool used = false;
    if (g.files.count) {
        for (const wchar_t* p = g.files.data; p < g.files.data + g.files.count; p += wcslen(p) + 1) {
            char path[1024 * 3];
            if (utf8_from_wide_trunc(path, sizeof(path), p) && !chat_att_add_path(path)) break;
        }
        used = true;
    } else if (g.text.count && attach_paste_is_long(g.text.data, g.text.count)) {
        if (AttachFile* a = next_slot()) {
            char name[64], err[256];
            snprintf(name, sizeof(name), "Pasted text %u.txt", ++s_paste_seq);
            if (attach_text(name, g.text.data, g.text.count, a, err, sizeof(err))) commit_slot();
            else flash_error(err);
        }
        used = true;
    } else if (!g.has_text && g.has_image) {
        char name[64];
        const bool jpeg = !g.png.count && g.encoded_jpeg;
        snprintf(name, sizeof(name), "Pasted image %u.%s", ++s_paste_seq, jpeg ? "jpg" : "png");
        if (g.png.count) add_encoded(name, &g.png);
        else if (g.encoded.count) add_encoded(name, &g.encoded);
        else flash_error("Couldn't read the image on the clipboard.");
        used = true;
    }
    grab_free(&g);
    return used;
}

void chat_att_paste_target(u32 imgui_id) { s_paste_target = imgui_id; }

static const char* (*s_prev_get_clipboard)(ImGuiContext*);

static const char* get_clipboard(ImGuiContext* ctx) {
    if (s_paste_target && ImGui::GetActiveID() == s_paste_target && paste_attachments()) return "";
    return s_prev_get_clipboard ? s_prev_get_clipboard(ctx) : nullptr;
}

APP_HOOK(chat_attach_init, HOOK_INIT) {
    ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
    s_prev_get_clipboard = pio.Platform_GetClipboardTextFn;
    pio.Platform_GetClipboardTextFn = get_clipboard;
    DragAcceptFiles((HWND)app_hwnd(), TRUE);
    // Dev: ADE_DEMO_ATTACH=<path>;<path>... starts with these in the composer (GUI checks).
    char paths[4096];
    const DWORD n = GetEnvironmentVariableA("ADE_DEMO_ATTACH", paths, sizeof(paths));
    if (!n || n >= sizeof(paths)) return;
    for (char* p = paths; *p;) {
        char* e = strchr(p, ';');
        if (e) *e = 0;
        if (*p) chat_att_add_path(p);
        if (!e) break;
        p = e + 1;
    }
}

APP_HOOK(chat_attach_shutdown, HOOK_SHUTDOWN) {
    for (u32 i = 0; i < s_att_count; ++i) attach_free(&s_atts[i]);
    s_att_count = 0;
}

// ---- preview -----------------------------------------------------------------------------------------------

void chat_text_preview_tooltip(const char* text) {
    constexpr u32 LINES = 14, COLS = 110;
    char buf[LINES * (COLS * 4 + 1) + 8];
    // ROOM: the newline, the "…" and the NUL always fit after the last byte taken. Malformed UTF-8 (a long run of
    // continuation bytes) can fill buf on the first line: later lines then add nothing, not even their newline.
    constexpr u32 ROOM = 8;
    u32 n = 0, lines = 0;
    const char* p = text ? text : "";
    while (*p && lines < LINES && n + ROOM < sizeof(buf)) {
        u32 col = 0;
        bool take = false;
        for (; *p && *p != '\n'; ++p) {
            if (((u8)*p & 0xC0) != 0x80) take = col++ < COLS;     // per character, continuation bytes follow it
            if (take && n + ROOM < sizeof(buf)) buf[n++] = *p == '\t' ? ' ' : *p;
        }
        buf[n++] = '\n';
        ++lines;
        if (*p) ++p;
    }
    if (*p) {
        memcpy(buf + n, "\xE2\x80\xA6", 3);
        n += 3;
    } else if (n) {
        --n;                    // the last line's newline
    }
    buf[n] = 0;
    ui_begin_tooltip();
    ImGui::PushTextWrapPos(-1.0f);
    ImGui::TextUnformatted(buf, buf + n);
    ImGui::PopTextWrapPos();
    ui_end_tooltip();
}
