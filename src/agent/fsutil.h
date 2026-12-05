#pragma once
// File system helpers for the tools and checkpoints. Paths are UTF-8, already normalized by path_resolve; Win32
// calls get "\\?\"-prefixed UTF-16 (long paths). Errors are short human-readable messages for tool results.
#include "agent/glob.h"
#include "core/vec.h"

// "C:\x" -> "\\?\C:\x", "\\srv\share\x" -> "\\?\UNC\srv\share\x". False when it doesn't fit.
bool fs_wide(const char* path8, wchar_t* out, u32 cap);

struct FsStat {
    bool exists, is_dir, is_link;
    u64 size;
    u64 mtime;          // FILETIME ticks
};
bool fs_stat(const char* path, FsStat* st);     // false (exists = false) when missing

// Sequential reads in chunks (large files).
struct FsFile { void* h; };
bool fs_open_read(const char* path, FsFile* f, char* err, u32 cap);
u32 fs_read_some(FsFile* f, void* buf, u32 n);      // 0 at the end or on error
void fs_close(FsFile* f);

// Whole file into `out` (replaces its contents; a NUL follows the data, not counted). Fails above `max` bytes.
bool fs_read(const char* path, Vec<char>* out, u64 max, char* err, u32 cap);
// Creates `dir` and its missing parents.
bool fs_mkdirs(const char* dir, char* err, u32 cap);
// Writes through a temp file in the same directory, then replaces the target (attributes kept when it existed).
// Missing parent directories are created.
bool fs_write_atomic(const char* path, const void* data, u32 len, char* err, u32 cap);
bool fs_delete(const char* path, char* err, u32 cap);
// Where `path` really is: links (symlinks, junctions, mount points), 8.3 short names and letter case resolved by
// the file system for its deepest existing ancestor, the missing rest appended as given. "C:\x", "\\srv\share\x",
// or "\\?\Volume{...}\x" for a volume without a drive letter. False when an existing entry can't be resolved (a
// dangling or inaccessible link). Touches the path: never call it for paths the user hasn't approved outside the
// roots (a "\\server\share" lookup sends NTLM credentials).
bool fs_real_path(const char* path, char* out, u32 cap);
// `path` (normalized, lexically inside `root`) as `root` + its real location relative to the real root (short
// names and case resolved). False when links lead it outside the root, or it can't be resolved.
bool fs_confine(const char* root, const char* path, char* out, u32 cap);
// Message for a Win32 error code: "<what>: access denied".
void fs_error(char* err, u32 cap, const char* what, u32 code);

// ---- text files ----
enum TextEnc : u8 { ENC_UTF8, ENC_UTF8_BOM, ENC_UTF16LE, ENC_UTF16BE };
struct TextFormat {
    u8 enc;
    bool crlf;          // every LF is part of a CRLF (and there is at least one)
};
// NUL bytes in the first 8 KB (files with a UTF-16 BOM excepted) or mostly control characters there. Invalid UTF-8
// (legacy code pages) is still text: its bytes are kept as they are.
bool text_is_binary(const char* data, u32 len);
// Raw file bytes -> UTF-8 (BOM stripped, UTF-16 converted) + detected format. False when not decodable.
bool text_decode(const char* data, u32 len, Vec<char>* out, TextFormat* fmt);
// UTF-8 -> bytes to save in `fmt`: CRLF files get every line ending as CRLF, BOM / UTF-16 re-applied.
void text_encode(const char* utf8, u32 len, const TextFormat* fmt, Vec<char>* out);
// In place: "\r\n" -> "\n".
void text_to_lf(Vec<char>* s);

// ---- directory walk ----
enum WalkAction : u8 { WALK_CONTINUE, WALK_SKIP_DIR, WALK_STOP };
struct WalkEntry {
    const char* rel;    // relative to the walk root, '/' separated
    const char* name;
    bool is_dir, is_link;
    u64 size, mtime;
    u32 depth;          // 0 = directly in the root
};
typedef WalkAction (*WalkFn)(void* user, const WalkEntry* e);
// Depth-first; directories are reported before their contents. Reparse points (junctions, symlinks) are reported but
// never descended. Returns false when `dir` can't be listed.
bool fs_walk(const char* dir, u32 max_depth, WalkFn fn, void* user);

void base64_encode(const void* data, u32 len, Vec<char>* out);
// Standard base64 (padding optional, line breaks skipped) into bytes. False on anything else.
bool base64_decode(const char* s, u32 len, Vec<char>* out);

// ---- media the models accept ----
constexpr u64 MEDIA_IMAGE_MAX = 3932160;        // 3.75 MB raw (5 MB base64, the providers' per-image limit)
constexpr u64 MEDIA_PDF_MAX = 10 * MiB;
// "image/png" / "image/jpeg" / "image/gif" / "image/webp" / "application/pdf" from the first bytes; null otherwise.
const char* media_sniff(const void* data, u32 len);
