#pragma once
// Chat titles (DESIGN.md §6 "Titles"): the first prompt titles a session right away (its first line), and a small
// model is asked in the background for a short name that replaces it (agent/title.cpp). The helpers here are pure.
#include "core/types.h"

constexpr u32 TITLE_CHARS_MAX = 60;         // code points kept of a title

// The provisional title of a prompt: its first non-blank line, tabs as spaces, cut at TITLE_CHARS_MAX code points,
// trailing spaces dropped. Returns its length in bytes (0 = nothing usable).
u32 title_from_prompt(const char* text, char* out, u32 cap);
// A model's answer → a title: the first non-blank line without a "Title:" label, markdown / quote marks around it
// or a trailing period, whitespace collapsed, cut like title_from_prompt. False when nothing is left.
bool title_clean(const char* reply, u32 len, char* out, u32 cap);
// The fast model asked for titles on a provider ("" = use the session's own model).
const char* title_model(u8 provider);
// The system prompt / user message of the title request. `prompt` is cut to a few KB on a UTF-8 boundary.
const char* title_system_prompt();
void title_user_message(const char* prompt, char* out, u32 cap);
