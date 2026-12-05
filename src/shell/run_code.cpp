// Shell code block -> shell + typed input (shell/run_code.h).
#include "shell/run_code.h"
#include <string.h>

namespace {
struct FenceShell {
    const char* name;
    u8 shell;
};
}  // namespace

static const FenceShell FENCES[] = {
    { "bash", RUN_BASH }, { "sh", RUN_BASH }, { "shell", RUN_BASH }, { "zsh", RUN_BASH },
    { "powershell", RUN_POWERSHELL }, { "ps", RUN_POWERSHELL }, { "ps1", RUN_POWERSHELL }, { "posh", RUN_POWERSHELL },
    { "pwsh", RUN_PWSH },
    { "cmd", RUN_CMD }, { "bat", RUN_CMD }, { "batch", RUN_CMD }, { "batchfile", RUN_CMD },
};

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

u8 run_shell_from_fence(const char* info, u32 len) {
    if (!info) return RUN_NONE;
    for (const FenceShell& f : FENCES) {
        const u32 n = (u32)strlen(f.name);
        if (n != len) continue;
        u32 i = 0;
        while (i < n && lower(info[i]) == f.name[i]) ++i;
        if (i == n) return f.shell;
    }
    return RUN_NONE;
}

const char* run_shell_name(u8 shell) {
    switch (shell) {
        case RUN_BASH: return "Git Bash";
        case RUN_POWERSHELL: return "PowerShell";
        case RUN_PWSH: return "PowerShell 7";
        case RUN_CMD: return "Command Prompt";
        default: return "";
    }
}

// Invisible formatting characters (3-byte UTF-8 at s, n bytes left): U+200B..U+200F (zero-width, LRM / RLM),
// U+202A..U+202E (bidi embeddings / overrides), U+2060..U+2069 (word joiner, invisible operators, bidi isolates),
// U+FEFF (BOM / zero-width no-break space).
static bool hidden_format(const u8* s, u32 n) {
    if (n < 3) return false;
    if (s[0] == 0xE2 && s[1] == 0x80) return (s[2] >= 0x8B && s[2] <= 0x8F) || (s[2] >= 0xAA && s[2] <= 0xAE);
    if (s[0] == 0xE2 && s[1] == 0x81) return s[2] >= 0xA0 && s[2] <= 0xA9;
    return s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF;
}

u8 run_code_input(const char* code, u32 len, char* out, u32 cap, u32* out_len) {
    *out_len = 0;
    if (!code) len = 0;
    if (len > RUN_CODE_MAX) return RUN_TOO_LONG;
    const u8* s = (const u8*)code;
    for (u32 i = 0; i < len; ++i) {
        const u8 c = s[i];
        if ((c < 0x20 && c != '\t' && c != '\n' && c != '\r') || c == 0x7F) return RUN_HIDDEN_CHARS;
        if (c == 0xC2 && i + 1 < len && s[i + 1] >= 0x80 && s[i + 1] <= 0x9F) return RUN_HIDDEN_CHARS;     // C1
        if (hidden_format(s + i, len - i)) return RUN_HIDDEN_CHARS;
    }
    while (len && (code[len - 1] == '\n' || code[len - 1] == '\r' || code[len - 1] == ' ' || code[len - 1] == '\t')) --len;
    u32 start = 0;      // leading blank lines
    for (u32 i = 0; i < len; ++i) {
        if (code[i] == '\n') start = i + 1;
        else if (code[i] != '\r' && code[i] != ' ' && code[i] != '\t') break;
    }
    if (start >= len) return RUN_EMPTY;
    u32 n = 0;
    for (u32 i = start; i < len; ++i) {
        const char c = code[i];
        if (c == '\r') continue;                        // CRLF -> LF -> Enter; a lone CR is dropped too
        const u32 need = c == '\t' ? 4 : 1;
        if (n + need + 1 > cap) return RUN_TOO_LONG;
        if (c == '\t') {
            memset(out + n, ' ', 4);
            n += 4;
        } else {
            out[n++] = c == '\n' ? '\r' : c;
        }
    }
    out[n++] = '\r';
    *out_len = n;
    return RUN_OK;
}

const char* run_refusal_text(u8 refusal) {
    switch (refusal) {
        case RUN_EMPTY: return "The code block is empty.";
        case RUN_TOO_LONG: return "The code block is too long to type into a terminal.";
        case RUN_HIDDEN_CHARS: return "The code block contains control or invisible characters: copy it instead.";
        default: return "";
    }
}
