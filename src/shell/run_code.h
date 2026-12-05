#pragma once
// "Run in terminal" for shell code blocks in model output (app/md_render.cpp → terminal_run_code): which shell a
// fence language means and the keystrokes that type the block into it. Pure. Model output is untrusted: the user
// clicks Run after reading the block, so what gets typed must be exactly what was shown (no hidden controls).
#include "zc/types.h"

enum RunShell : u8 { RUN_NONE, RUN_BASH, RUN_POWERSHELL, RUN_PWSH, RUN_CMD };

constexpr u32 RUN_CODE_MAX = 16 * 1024;     // bytes of code; longer blocks aren't typed

// Fence info word -> shell: bash / sh / shell / zsh, powershell / ps / ps1 / posh, pwsh, cmd / bat / batch.
// RUN_NONE for anything else, including transcripts with prompts and output (console, shellsession).
u8 run_shell_from_fence(const char* info, u32 len);
const char* run_shell_name(u8 shell);       // "Git Bash", "PowerShell", ...; "" for RUN_NONE

enum RunRefusal : u8 { RUN_OK, RUN_EMPTY, RUN_TOO_LONG, RUN_HIDDEN_CHARS };

// The block as typed input: lines joined by Enter ("\r", CRLF / LF in), a final Enter, trailing blank lines dropped,
// tabs as spaces (Tab would complete). Refuses control characters (C0 except tab / line ends, DEL, C1) and invisible
// formatting characters (bidi overrides / isolates, zero-width, BOM) that would make the typed text differ from the
// shown one. out gets *out_len bytes (not NUL-terminated); cap >= RUN_CODE_MAX * 4 + 1 always fits.
u8 run_code_input(const char* code, u32 len, char* out, u32 cap, u32* out_len);
const char* run_refusal_text(u8 refusal);
