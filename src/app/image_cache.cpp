// Decoded image textures (app/image_preview.h): base64 → WIC (worker thread) → BGRA pixels → D3D11 texture (UI
// thread). Entries are keyed by the data's address plus a hash of its start, and by a power-of-two edge bucket, so
// a chip, a thumbnail and the viewer each get a texture of their own size. Least recently used entries are reused.
#include "agent/fsutil.h"
#include "app/app.h"
#include "app/image_preview.h"
#include "app/panel.h"
#include "core/vec.h"
#include <string.h>
#include <windows.h>
#include <d3d11.h>
#include <wincodec.h>

namespace {
enum ImgState : u8 {
    IMG_FREE,
    IMG_QUEUED,         // b64 holds a copy; waiting for the worker
    IMG_DECODING,       // the worker owns b64 / pixels
    IMG_DECODED,        // pixels ready for the upload
    IMG_READY,          // srv
    IMG_FAILED,
};

struct ImgSlot {
    u8 state;
    u64 key;
    u32 bucket;                 // longest texture side asked for
    Vec<char> b64;
    Vec<u8> pixels;             // BGRA, tw * th
    u32 tw, th;                 // texture size
    u32 w, h;                   // image size
    ID3D11ShaderResourceView* srv;
    f64 used;                   // ImGui time it was last asked for
};
}  // namespace

constexpr u32 IMG_SLOTS = 48;
constexpr u32 IMG_B64_MAX = 24 * MiB;           // larger data isn't previewed
constexpr u64 IMG_PIXELS_MAX = 80ull * 1000 * 1000;   // source images bigger than this aren't decoded
constexpr f64 IMG_IDLE_SECONDS = 60.0;          // textures unused this long are released

static ImgSlot s_slots[IMG_SLOTS];
static SRWLOCK s_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE s_cv = CONDITION_VARIABLE_INIT;
static HANDLE s_thread;
static bool s_quit;

// ---- worker ----------------------------------------------------------------------------------------------

namespace {
struct Decoded {
    Vec<u8> pixels;
    u32 tw, th, w, h;
};
}  // namespace

// The WIC container of a PNG / JPEG / GIF / WebP (media_sniff), else null. The data may come from a session file
// or a tool result: only these four decoders ever see it, never whatever other codecs are installed.
static const GUID* image_container(const Vec<char>* bytes) {
    const char* mime = media_sniff(bytes->data, bytes->count);
    if (!mime) return nullptr;
    if (!strcmp(mime, "image/png")) return &GUID_ContainerFormatPng;
    if (!strcmp(mime, "image/jpeg")) return &GUID_ContainerFormatJpeg;
    if (!strcmp(mime, "image/gif")) return &GUID_ContainerFormatGif;
    if (!strcmp(mime, "image/webp")) return &GUID_ContainerFormatWebp;
    return nullptr;
}

// Decodes b64 scaled so its longest side is at most `bucket` into BGRA pixels.
static bool decode(IWICImagingFactory* f, const Vec<char>* b64, u32 bucket, Decoded* out) {
    Vec<char> bytes = {};
    const GUID* container = nullptr;
    if (!base64_decode(b64->data, b64->count, &bytes) || !bytes.count || !(container = image_container(&bytes))) {
        vec_free(&bytes);
        return false;
    }
    IWICStream* st = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    UINT w = 0, h = 0;
    bool ok = SUCCEEDED(f->CreateStream(&st)) && SUCCEEDED(st->InitializeFromMemory((BYTE*)bytes.data, bytes.count)) &&
              SUCCEEDED(f->CreateDecoder(*container, nullptr, &dec)) && SUCCEEDED(dec->Initialize(st, WICDecodeMetadataCacheOnDemand)) &&
              SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w && h &&
              (u64)w * h <= IMG_PIXELS_MAX && SUCCEEDED(f->CreateFormatConverter(&conv)) &&
              SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom));
    UINT tw = w, th = h;
    IWICBitmapSource* src = conv;
    if (ok && (w > bucket || h > bucket)) {
        const f64 k = (f64)bucket / (f64)(w > h ? w : h);
        tw = (UINT)(w * k + 0.5);
        th = (UINT)(h * k + 0.5);
        if (!tw) tw = 1;
        if (!th) th = 1;
        ok = SUCCEEDED(f->CreateBitmapScaler(&scaler)) && SUCCEEDED(scaler->Initialize(conv, tw, th, WICBitmapInterpolationModeFant));
        src = scaler;
    }
    if (ok) ok = vec_reserve(&out->pixels, tw * th * 4) && SUCCEEDED(src->CopyPixels(nullptr, tw * 4, tw * th * 4, out->pixels.data));
    if (ok) {
        out->pixels.count = tw * th * 4;
        out->tw = tw;
        out->th = th;
        out->w = w;
        out->h = h;
    }
    if (scaler) scaler->Release();
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    if (st) st->Release();
    vec_free(&bytes);
    return ok;
}

static DWORD WINAPI worker(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* f = nullptr;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
    AcquireSRWLockExclusive(&s_lock);
    while (!s_quit) {
        ImgSlot* job = nullptr;
        for (u32 i = 0; i < IMG_SLOTS && !job; ++i)
            if (s_slots[i].state == IMG_QUEUED) job = &s_slots[i];
        if (!job) {
            SleepConditionVariableSRW(&s_cv, &s_lock, INFINITE, 0);
            continue;
        }
        job->state = IMG_DECODING;      // the UI leaves the slot alone until it changes
        ReleaseSRWLockExclusive(&s_lock);
        Decoded d = {};
        const bool ok = f && decode(f, &job->b64, job->bucket, &d);
        vec_free(&job->b64);
        AcquireSRWLockExclusive(&s_lock);
        job->state = ok ? IMG_DECODED : IMG_FAILED;
        if (ok) {
            job->pixels = d.pixels;
            job->tw = d.tw;
            job->th = d.th;
            job->w = d.w;
            job->h = d.h;
        } else {
            vec_free(&d.pixels);
        }
        app_wake();
    }
    ReleaseSRWLockExclusive(&s_lock);
    if (f) f->Release();
    CoUninitialize();
    return 0;
}

// ---- UI thread -------------------------------------------------------------------------------------------

static u64 key_of(const char* b64) {
    u64 h = 1469598103934665603ull ^ (u64)(uintptr_t)b64;
    for (u32 i = 0; i < 512 && b64[i]; ++i) h = (h ^ (u8)b64[i]) * 1099511628211ull;
    return h;
}

static u32 bucket_of(f32 edge) {
    u32 b = 64;
    while (b < 4096 && (f32)b < edge) b *= 2;
    return b;
}

static void slot_release(ImgSlot* s) {
    if (s->srv) s->srv->Release();
    vec_free(&s->b64);
    vec_free(&s->pixels);
    *s = {};
}

static bool upload(ImgSlot* s) {
    ID3D11Device* dev = (ID3D11Device*)app_d3d_device();
    if (!dev || s->tw > 16384 || s->th > 16384) return false;
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = s->tw;
    d.Height = s->th;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = { s->pixels.data, s->tw * 4, 0 };
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&d, &init, &tex))) return false;
    const bool ok = SUCCEEDED(dev->CreateShaderResourceView(tex, nullptr, &s->srv));
    tex->Release();
    return ok;
}

static void start_worker() {
    if (s_thread) return;
    s_thread = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
}

// A slot for a new entry: a free one, else the least recently used one not in use this frame.
static ImgSlot* take_slot(f64 now) {
    ImgSlot* best = nullptr;
    for (u32 i = 0; i < IMG_SLOTS; ++i) {
        ImgSlot* s = &s_slots[i];
        if (s->state == IMG_FREE) return s;
        if (s->state == IMG_DECODING || s->used >= now) continue;
        if (!best || s->used < best->used) best = s;
    }
    if (best) slot_release(best);
    return best;
}

ImageTex image_tex(const char* b64, f32 edge, bool load) {
    ImageTex r = {};
    if (!b64 || !b64[0]) {
        r.failed = true;
        return r;
    }
    const u64 key = key_of(b64);
    const u32 bucket = bucket_of(edge);
    const f64 now = ImGui::GetTime();
    AcquireSRWLockExclusive(&s_lock);
    ImgSlot* hit = nullptr;
    ImgSlot* fallback = nullptr;            // a ready decode of the same image at another size
    for (u32 i = 0; i < IMG_SLOTS; ++i) {
        ImgSlot* s = &s_slots[i];
        if (s->state == IMG_FREE || s->key != key) continue;
        if (s->state == IMG_DECODED) {
            if (!upload(s)) s->state = IMG_FAILED;
            else s->state = IMG_READY;
            vec_free(&s->pixels);
        }
        if (s->bucket == bucket) hit = s;
        else if (s->state == IMG_READY && (!fallback || s->bucket > fallback->bucket)) fallback = s;
        if (s->w) {
            r.w = s->w;
            r.h = s->h;
        }
    }
    if (!hit && load) {
        // Copy the data now (the transcript's pool may move); a decode at most once per entry.
        const size_t n = strnlen(b64, IMG_B64_MAX + 1);
        if (n > IMG_B64_MAX) {
            r.failed = true;
        } else if ((hit = take_slot(now)) != nullptr) {
            hit->key = key;
            hit->bucket = bucket;
            if (vec_append(&hit->b64, b64, (u32)n)) {
                hit->state = IMG_QUEUED;
                start_worker();
                WakeConditionVariable(&s_cv);
            } else {
                hit->state = IMG_FAILED;
            }
        }
    }
    if (hit) {
        hit->used = now;
        r.failed = hit->state == IMG_FAILED;
        if (hit->state == IMG_READY) r.srv = hit->srv;
    }
    if (!r.srv && fallback) {
        fallback->used = now;
        r.srv = fallback->srv;
    }
    ReleaseSRWLockExclusive(&s_lock);
    return r;
}

APP_HOOK(image_cache_idle, HOOK_FRAME) {
    const f64 now = ImGui::GetTime();
    AcquireSRWLockExclusive(&s_lock);
    for (u32 i = 0; i < IMG_SLOTS; ++i) {
        ImgSlot* s = &s_slots[i];
        if ((s->state == IMG_READY || s->state == IMG_FAILED) && now - s->used > IMG_IDLE_SECONDS) slot_release(s);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

APP_HOOK(image_cache_shutdown, HOOK_SHUTDOWN) {
    if (s_thread) {
        AcquireSRWLockExclusive(&s_lock);
        s_quit = true;
        ReleaseSRWLockExclusive(&s_lock);
        WakeConditionVariable(&s_cv);
        if (WaitForSingleObject(s_thread, 5000) != WAIT_OBJECT_0) return;      // stuck in a decode: leave it all
        CloseHandle(s_thread);
        s_thread = nullptr;
    }
    for (u32 i = 0; i < IMG_SLOTS; ++i) slot_release(&s_slots[i]);
}
