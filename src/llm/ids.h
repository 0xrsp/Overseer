#pragma once
// Small enums shared by llm/, acct/, agent/, app/.
#include "core/types.h"

enum Provider : u8 {
    PROV_NONE,
    PROV_ANTHROPIC,         // Messages API
    PROV_OPENAI,            // Responses API (API keys and Sign in with ChatGPT)
    PROV_GOOGLE,            // Gemini API
    PROV_COMPAT,            // OpenAI-compatible chat completions (Ollama, LM Studio, OpenRouter, ...)
    PROV_HARNESS,           // an ACP harness ran the turn (Claude Code / Codex / Antigravity)
    PROV_COUNT
};
const char* provider_id(u8 p);      // "anthropic", "openai", "google", "compat", "harness"; "" for none
u8 provider_from_id(const char* id);   // PROV_NONE when unknown

// Reasoning effort, one scale for every provider; each model accepts a subset (ModelCaps.effort_mask).
enum Effort : u8 { EFF_NONE, EFF_MINIMAL, EFF_LOW, EFF_MEDIUM, EFF_HIGH, EFF_XHIGH, EFF_MAX, EFF_COUNT, EFF_DEFAULT = 0xFF };
const char* effort_id(u8 e);        // "none" .. "max"; "default" for EFF_DEFAULT
u8 effort_from_id(const char* id);  // EFF_DEFAULT when unknown
