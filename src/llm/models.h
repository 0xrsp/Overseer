#pragma once
// Model capability table (DESIGN.md §5): compiled-in rows per provider (llm/models_<provider>.cpp, registered with
// MODELS_REGISTER), merged at run time with the providers' model lists. The UI's effort dropdown shows exactly
// effort_mask; adapters map Effort to the provider parameter by effort_kind.
#include "core/types.h"
#include "llm/ids.h"

enum EffortKind : u8 {
    EK_NONE,                // no reasoning control
    EK_ANTHROPIC,           // output_config.effort (low..max); adaptive thinking
    EK_OPENAI,              // reasoning.effort (none..max)
    EK_GEMINI_LEVEL,        // thinking_level (minimal..xhigh), Gemini 3+
    EK_GEMINI_BUDGET,       // thinking_budget tokens, Gemini 2.5 (Effort mapped to a budget)
};

enum ModelFlags : u16 {
    MF_IMAGES = 1,          // image input
    MF_PDF = 2,             // PDF / document input
    MF_WEB_SEARCH = 4,      // provider-native web search tool
    MF_PRO_MODE = 8,        // OpenAI reasoning mode standard / pro
    MF_APPLY_PATCH = 16,    // trained on the apply_patch tool format (OpenAI)
    MF_THINKING_OFF = 32,   // thinking can be disabled (Anthropic thinking.disabled)
    MF_DEPRECATED = 64,
    MF_FROM_API = 128,      // row synthesized from a model list endpoint (unknown model, conservative defaults)
};

struct ModelCaps {
    const char* id;         // API model id; also matches dated snapshots that start with it ("<id>-2026...")
    const char* name;       // display name
    u8 provider;            // Provider
    u8 effort_kind;         // EffortKind
    u8 effort_mask;         // bit (1 << Effort) per accepted value
    u8 effort_default;      // Effort the API uses when the parameter is left out
    u32 context;            // input context window, tokens
    u32 max_output;         // output limit, tokens (thinking included)
    u32 default_output;     // max_tokens we send by default
    u16 flags;              // ModelFlags
    f32 price_in, price_out, price_cache_read, price_cache_write;   // USD per Mtok (display only; 0 = unknown)
};

constexpr u8 effort_bit(u8 e) { return (u8)(1u << e); }

struct ModelTable {
    const ModelCaps* rows;
    u32 count;
    ModelTable* next;
};
void models_register(ModelTable* t);
struct ModelsAutoReg { ModelsAutoReg(ModelTable* t) { models_register(t); } };
#define MODELS_REGISTER(rows)                                                     \
    static ModelTable rows##_table = { rows, (u32)(sizeof(rows) / sizeof((rows)[0])), nullptr }; \
    static ModelsAutoReg rows##_autoreg(&rows##_table)

// Exact id, else the longest row id that `id` starts with followed by '-' or '@' (dated snapshots). Null if none.
const ModelCaps* model_find(u8 provider, const char* id);
// Known rows of a provider (non-deprecated first, table order). Returns the count written (≤ cap).
u32 model_list(u8 provider, const ModelCaps** out, u32 cap);
// Caps for any id: the table row, else conservative defaults for the provider (MF_FROM_API, effort per provider).
// `scratch` receives the synthesized row; `id` must outlive the result.
const ModelCaps* model_caps(u8 provider, const char* id, ModelCaps* scratch);
// Effort to send: `want` if the model accepts it, else the nearest accepted value; EFF_DEFAULT stays EFF_DEFAULT.
u8 model_effort(const ModelCaps* m, u8 want);
