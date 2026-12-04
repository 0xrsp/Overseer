#pragma once
// Image previews (UI thread): attachment thumbnails in the composer and the chat, and a full-window viewer.
// image_cache.cpp decodes base64 image data with WIC on a worker thread into D3D11 textures (LRU cache);
// image_view.cpp draws them.
#include "core/types.h"
#include "imgui.h"

struct ImageTex {
    void* srv;              // ID3D11ShaderResourceView* (ImTextureID); null while decoding or when it failed
    u32 w, h;               // the image's own size; 0 until known
    bool failed;            // not an image WIC can decode
};

// `b64`: NUL-terminated base64 image (a transcript part's / attachment's data). `edge`: the longest side it will be
// drawn at, in pixels; the texture is at least that big (at most the image's size). A miss starts a decode and
// returns a smaller decode of the same image when there is one (else srv null), and wakes the UI when done.
// load == false: only looks (layout of messages off screen).
ImageTex image_tex(const char* b64, f32 edge, bool load = true);

// Size of a w x h image fitted into max_w x max_h, never enlarged.
ImVec2 image_fit(u32 w, u32 h, f32 max_w, f32 max_h);
// Draws `t` into [a, b] with rounded corners; a placeholder while it decodes.
void image_draw(ImDrawList* dl, ImageTex t, ImVec2 a, ImVec2 b, f32 rounding);
// Opens the viewer on an image (copies b64; `name` shown under it).
void image_viewer_open(const char* b64, const char* name);
