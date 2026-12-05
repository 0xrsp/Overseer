#pragma once
// Address-bar input → URL (pure).
#include "core/types.h"

// Trims and normalizes what the user (or the agent) typed:
//   ""                          → about:blank
//   has "<scheme>://"           → unchanged (http, https, file, ...)
//   about: data: view-source: chrome: devtools:  → unchanged
//   javascript:...              → rejected (false)
//   localhost[:port][/...], 127.x.x.x, [::1], 0.0.0.0  → http://...
//   C:\path, C:/path, \\server\share  → file:///C:/path, file://server/share
//   anything else               → https://...
// Spaces inside become %20. False when rejected or it doesn't fit `cap`.
bool url_normalize_input(const char* in, char* out, u32 cap);

// "file:///C:/a%20b/c?x" → "C:\a b\c", "file://server/share/x" → "\\server\share\x" (percent-decoded, query /
// fragment dropped; "localhost" counts as no host). Not normalized: `..` segments stay for the caller to resolve.
// False when not a file: URL, not an absolute drive / UNC path, it decodes to control characters, or it doesn't fit.
bool url_file_path(const char* url, char* out, u32 cap);

// "https://a.b:8080/x?y" → "https://a.b:8080" (http / https / ws / wss only). False otherwise.
bool url_origin(const char* url, char* out, u32 cap);
