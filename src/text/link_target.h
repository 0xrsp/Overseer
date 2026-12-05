#pragma once
// What a markdown link in model output points at (pure). Model output is untrusted: only web / mail URLs and local
// file paths are accepted, never other URL schemes (they start arbitrary protocol handlers) or UNC / device paths
// (a "\\server\share" lookup sends the user's NTLM credentials).
#include "zc/types.h"

enum LinkKind : u8 {
    LINK_NONE,          // not opened
    LINK_WEB,           // http:// / https:// / mailto: — `out` = the URL, non-ASCII as %XX; url_web_safe (http(s))
                        // or the same character rules (mailto) hold, so nothing a command line splits on
    LINK_FILE,          // `out` = normalized absolute path ("C:\p\src\a.png")
};

// File links: "file:///C:/x", "C:\x" / "C:/x" / "/C:/x", or a relative path ("src/a.png", "./a.png", "/src/a.png")
// joined onto `base` (the chat's folder; null / "" = relative paths aren't links). %XX escapes are decoded, a
// "#L12" fragment, "?query" and a ":12" / ":12:3" line suffix are dropped.
u8 link_target(const char* url, u32 len, const char* base, char* out, u32 cap);
// The file is an image the viewer shows (png / jpg / jpeg / gif / webp, by extension).
bool link_is_image(const char* path);
