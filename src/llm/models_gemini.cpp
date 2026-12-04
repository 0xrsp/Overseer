// Gemini models, read 2026-12-04 from aistudio.google.com/docs (models/<id>, thinking "Thinking levels" table,
// pricing: paid tier, USD per Mtok, text/image/video input, prompts <= 200K where tiered; cache = implicit cache read).
// - Gemini 4: unified 1,048,576-token window; one streaming request returns at most 65,536 tokens (long decode via
//   continuation_token is not used), so max_output = 65,536.
// - gemini-2.5-pro / gemini-2.5-flash are deprecated and routed to gemini-3.8-flash / gemini-3.5-flash-lite with
//   their API rules (thinking_level, mandatory signatures): their rows follow the target model.
//   Only gemini-2.5-flash-lite still thinks with a token budget (EK_GEMINI_BUDGET, 512..24576, off by default).
// - gemini-3.8 / 3.6 Flash prices are the 2026 prices; they double on 2027-01-01.
#include "llm/models.h"

namespace {

constexpr u8 bit(u8 e) { return effort_bit(e); }
constexpr u8 LMH = bit(EFF_LOW) | bit(EFF_MEDIUM) | bit(EFF_HIGH);
constexpr u8 LMH_X = LMH | bit(EFF_XHIGH);
constexpr u8 MIN_LMH = bit(EFF_MINIMAL) | LMH;
constexpr u8 BUDGET = bit(EFF_NONE) | bit(EFF_MINIMAL) | LMH;

constexpr u16 BASE = MF_IMAGES | MF_PDF | MF_WEB_SEARCH;
constexpr u16 OLD = BASE | MF_DEPRECATED;
constexpr u32 CTX = 1048576, OUT = 65536;

const ModelCaps s_gemini_models[] = {
    // id, name, provider, effort kind, levels, default level, context, max output, default output, flags,
    // $ in, out, cache read, cache write
    { "gemini-4-carbon", "Gemini 4 Carbon", PROV_GOOGLE, EK_GEMINI_LEVEL, LMH, EFF_MEDIUM, CTX, OUT, OUT, BASE, 4.0f, 20.0f, 0.2f, 0.0f },
    { "gemini-4-neon", "Gemini 4 Neon", PROV_GOOGLE, EK_GEMINI_LEVEL, LMH_X, EFF_HIGH, CTX, OUT, OUT, BASE, 3.0f, 15.0f, 0.15f, 0.0f },
    { "gemini-4-hydrogen", "Gemini 4 Hydrogen", PROV_GOOGLE, EK_GEMINI_LEVEL, LMH_X, EFF_HIGH, CTX, OUT, OUT, BASE, 1.5f, 7.5f, 0.075f, 0.0f },
    { "gemini-3.8-flash", "Gemini 3.8 Flash", PROV_GOOGLE, EK_GEMINI_LEVEL, LMH, EFF_MEDIUM, CTX, OUT, OUT, BASE, 0.75f, 3.75f, 0.075f, 0.0f },
    { "gemini-3.6-flash", "Gemini 3.6 Flash", PROV_GOOGLE, EK_GEMINI_LEVEL, MIN_LMH, EFF_MEDIUM, CTX, OUT, OUT, BASE, 0.75f, 3.75f, 0.075f, 0.0f },
    { "gemini-3.5-flash-lite", "Gemini 3.5 Flash-Lite", PROV_GOOGLE, EK_GEMINI_LEVEL, MIN_LMH, EFF_MINIMAL, CTX, OUT, OUT, BASE, 0.3f, 2.5f, 0.03f, 0.0f },
    { "gemini-3.1-pro-preview", "Gemini 3.1 Pro Preview", PROV_GOOGLE, EK_GEMINI_LEVEL, LMH, EFF_HIGH, CTX, OUT, OUT, BASE, 2.0f, 12.0f, 0.2f, 0.0f },
    { "gemini-3.1-flash-lite", "Gemini 3.1 Flash-Lite", PROV_GOOGLE, EK_GEMINI_LEVEL, MIN_LMH, EFF_MINIMAL, CTX, OUT, OUT, BASE, 0.25f, 1.5f, 0.025f, 0.0f },
    { "gemini-3-flash-preview", "Gemini 3 Flash Preview", PROV_GOOGLE, EK_GEMINI_LEVEL, MIN_LMH, EFF_HIGH, CTX, OUT, OUT, BASE, 0.5f, 3.0f, 0.05f, 0.0f },
    { "gemini-2.5-flash-lite", "Gemini 2.5 Flash-Lite", PROV_GOOGLE, EK_GEMINI_BUDGET, BUDGET, EFF_NONE, CTX, OUT, OUT, BASE, 0.1f, 0.4f, 0.01f, 0.0f },

    // deprecated: routed to a newer model (prices and rules of the target)
    { "gemini-4-argon", "Gemini 4 Argon", PROV_GOOGLE, EK_GEMINI_LEVEL, LMH, EFF_MEDIUM, CTX, OUT, OUT, OLD, 4.0f, 20.0f, 0.2f, 0.0f },
    { "gemini-3.7-flash", "Gemini 3.7 Flash", PROV_GOOGLE, EK_GEMINI_LEVEL, LMH, EFF_MEDIUM, CTX, OUT, OUT, OLD, 0.75f, 3.75f, 0.075f, 0.0f },
    { "gemini-3.5-flash", "Gemini 3.5 Flash", PROV_GOOGLE, EK_GEMINI_LEVEL, MIN_LMH, EFF_MEDIUM, CTX, OUT, OUT, OLD, 0.75f, 3.75f, 0.075f, 0.0f },
    { "gemini-2.5-pro", "Gemini 2.5 Pro", PROV_GOOGLE, EK_GEMINI_LEVEL, LMH, EFF_MEDIUM, CTX, OUT, OUT, OLD, 0.75f, 3.75f, 0.075f, 0.0f },
    { "gemini-2.5-flash", "Gemini 2.5 Flash", PROV_GOOGLE, EK_GEMINI_LEVEL, MIN_LMH, EFF_MINIMAL, CTX, OUT, OUT, OLD, 0.3f, 2.5f, 0.03f, 0.0f },
};

}  // namespace

MODELS_REGISTER(s_gemini_models);
