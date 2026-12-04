#pragma once
// Files the user attaches to a prompt (composer: file picker, paste, drag & drop), turned into what sess_send takes:
// images / PDFs as base64, text files as UTF-8, anything else (binary files, folders) as a note with its path so an
// agent with tools can look at it. Bounded sizes; a bad file is an error message, never a crash.
#include "agent/session.h"
#include "core/vec.h"

enum AttachKind : u8 {
    ATTK_IMAGE,                 // data = base64
    ATTK_PDF,                   // data = base64
    ATTK_TEXT,                  // data = UTF-8 text (pasted text too)
    ATTK_REF,                   // data = note naming the path (binary file, folder)
};

enum AttachLoad : u8 { ATTL_OK, ATTL_ERROR, ATTL_IMAGE_TOO_LARGE };

constexpr u64 ATTACH_TEXT_MAX = 1024 * 1024;        // text attachment bytes (UTF-8)
#define ATTACH_MIME_FOLDER "inode/directory"        // ATTK_REF of a folder

struct AttachFile {
    u8 kind;                    // AttachKind
    char name[128];             // file name shown and given to the model
    char mime[32];
    char path[1024];            // source path ("" for pasted content)
    Vec<char> data;             // NUL-terminated (see AttachKind)
    u64 bytes;                  // size of the original content
    u32 lines;                  // text: line count
};

// Reads `path` (UTF-8) into `out`. ATTL_IMAGE_TOO_LARGE: an image over MEDIA_IMAGE_MAX (the caller may downscale it
// and use attach_media); err says why on anything but ATTL_OK.
u8 attach_load(const char* path, AttachFile* out, char* err, u32 cap);
// Image / PDF bytes (sniffed, e.g. a pasted PNG) as `name`. False (err) when not a supported format or too large.
bool attach_media(const char* name, const void* data, u32 len, AttachFile* out, char* err, u32 cap);
// Text as `name` (pasted text). False when empty or over ATTACH_TEXT_MAX.
bool attach_text(const char* name, const char* text, u32 len, AttachFile* out, char* err, u32 cap);
void attach_free(AttachFile* a);
// The view sess_send takes (pointers into `a`).
Attachment attach_view(const AttachFile* a);

// Pasted text this long becomes an attachment instead of going into the prompt.
constexpr u32 ATTACH_PASTE_LINES = 40;
constexpr u32 ATTACH_PASTE_BYTES = 4000;
bool attach_paste_is_long(const char* text, u32 len);
u32 attach_count_lines(const char* text, u32 len);
