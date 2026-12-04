// OpenAI models, read 2026-12-04 from developers.openai.com/api/docs/models/<id> (efforts, context, max output,
// tools, standard prices per Mtok for <= 272K-token prompts) and the reasoning guide (pro reasoning mode on GPT-5.6
// and GPT-6.x; effort defaults: "medium" unless the model page says otherwise).
// default_output: OpenAI asks to reserve >= 25K tokens for reasoning + output; a high max_output_tokens costs
// nothing extra, so reasoning models get 64K.
#include "llm/models.h"

namespace {

constexpr u8 bit(u8 e) { return effort_bit(e); }
constexpr u8 NONE_TO_MAX = bit(EFF_NONE) | bit(EFF_LOW) | bit(EFF_MEDIUM) | bit(EFF_HIGH) | bit(EFF_XHIGH) | bit(EFF_MAX);
constexpr u8 LOW_TO_MAX = bit(EFF_LOW) | bit(EFF_MEDIUM) | bit(EFF_HIGH) | bit(EFF_XHIGH) | bit(EFF_MAX);
constexpr u8 NONE_TO_XHIGH = bit(EFF_NONE) | bit(EFF_LOW) | bit(EFF_MEDIUM) | bit(EFF_HIGH) | bit(EFF_XHIGH);
constexpr u8 LOW_TO_XHIGH = bit(EFF_LOW) | bit(EFF_MEDIUM) | bit(EFF_HIGH) | bit(EFF_XHIGH);
constexpr u8 MEDIUM_TO_XHIGH = bit(EFF_MEDIUM) | bit(EFF_HIGH) | bit(EFF_XHIGH);
constexpr u8 NONE_TO_HIGH = bit(EFF_NONE) | bit(EFF_LOW) | bit(EFF_MEDIUM) | bit(EFF_HIGH);
constexpr u8 MINIMAL_TO_HIGH = bit(EFF_MINIMAL) | bit(EFF_LOW) | bit(EFF_MEDIUM) | bit(EFF_HIGH);
constexpr u8 LOW_TO_HIGH = bit(EFF_LOW) | bit(EFF_MEDIUM) | bit(EFF_HIGH);

constexpr u16 BASE = MF_IMAGES | MF_PDF | MF_WEB_SEARCH;
constexpr u16 GPT6 = BASE | MF_APPLY_PATCH | MF_PRO_MODE;       // GPT-5.6 / GPT-6.x: standard + pro reasoning modes
constexpr u16 PATCH = BASE | MF_APPLY_PATCH;
constexpr u16 OLD = BASE | MF_DEPRECATED;

constexpr u32 CTX_1M = 1050000, CTX_400K = 400000;
constexpr u32 OUT_128K = 128000, DEF_OUT = 64000;

const ModelCaps s_openai_models[] = {
    // id, name, provider, effort kind, efforts, default effort, context, max output, default output, flags,
    // $ in, out, cache read, cache write (30-minute retention)
    { "gpt-6.2-astra", "GPT-6.2 Astra", PROV_OPENAI, EK_OPENAI, LOW_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 8.0f, 40.0f, 0.4f, 10.0f },
    { "gpt-6.2-sol", "GPT-6.2 Sol", PROV_OPENAI, EK_OPENAI, LOW_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 2.0f, 10.0f, 0.1f, 2.5f },
    { "gpt-6.1-terra", "GPT-6.1 Terra", PROV_OPENAI, EK_OPENAI, NONE_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 1.0f, 5.0f, 0.05f, 1.25f },
    { "gpt-6.1-sol", "GPT-6.1 Sol", PROV_OPENAI, EK_OPENAI, LOW_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 2.0f, 10.0f, 0.1f, 2.5f },
    { "gpt-6-astra", "GPT-6 Astra", PROV_OPENAI, EK_OPENAI, LOW_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 10.0f, 50.0f, 1.0f, 12.5f },
    { "gpt-6-sol", "GPT-6 Sol", PROV_OPENAI, EK_OPENAI, NONE_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 2.0f, 10.0f, 0.2f, 2.5f },
    { "gpt-6-luna", "GPT-6 Luna", PROV_OPENAI, EK_OPENAI, NONE_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 0.1f, 0.5f, 0.01f, 0.125f },
    { "gpt-5.6-sol", "GPT-5.6 Sol", PROV_OPENAI, EK_OPENAI, NONE_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 5.0f, 30.0f, 0.5f, 6.25f },
    { "gpt-5.6", "GPT-5.6 (Sol)", PROV_OPENAI, EK_OPENAI, NONE_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 5.0f, 30.0f, 0.5f, 6.25f },
    { "gpt-5.6-terra", "GPT-5.6 Terra", PROV_OPENAI, EK_OPENAI, NONE_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 2.0f, 12.0f, 0.2f, 2.5f },
    { "gpt-5.6-luna", "GPT-5.6 Luna", PROV_OPENAI, EK_OPENAI, NONE_TO_MAX, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, GPT6, 0.2f, 1.2f, 0.02f, 0.25f },
    { "gpt-5.5", "GPT-5.5", PROV_OPENAI, EK_OPENAI, NONE_TO_XHIGH, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, PATCH, 5.0f, 30.0f, 0.5f, 0.0f },
    { "gpt-5.5-pro", "GPT-5.5 Pro", PROV_OPENAI, EK_OPENAI, MEDIUM_TO_XHIGH, EFF_HIGH, CTX_1M, OUT_128K, DEF_OUT, BASE, 30.0f, 180.0f, 0.0f, 0.0f },
    { "gpt-5.4", "GPT-5.4", PROV_OPENAI, EK_OPENAI, NONE_TO_XHIGH, EFF_NONE, CTX_1M, OUT_128K, DEF_OUT, PATCH, 2.5f, 15.0f, 0.25f, 0.0f },
    { "gpt-5.4-pro", "GPT-5.4 Pro", PROV_OPENAI, EK_OPENAI, MEDIUM_TO_XHIGH, EFF_MEDIUM, CTX_1M, OUT_128K, DEF_OUT, PATCH, 30.0f, 180.0f, 0.0f, 0.0f },
    { "gpt-5.4-mini", "GPT-5.4 mini", PROV_OPENAI, EK_OPENAI, NONE_TO_XHIGH, EFF_NONE, CTX_400K, OUT_128K, DEF_OUT, PATCH, 0.75f, 4.5f, 0.075f, 0.0f },
    { "gpt-5.2", "GPT-5.2", PROV_OPENAI, EK_OPENAI, NONE_TO_XHIGH, EFF_NONE, CTX_400K, OUT_128K, DEF_OUT, PATCH, 1.75f, 14.0f, 0.175f, 0.0f },
    // GPT-5.2 Pro: default effort not stated on its page
    { "gpt-5.2-pro", "GPT-5.2 Pro", PROV_OPENAI, EK_OPENAI, MEDIUM_TO_XHIGH, EFF_MEDIUM, CTX_400K, OUT_128K, DEF_OUT, BASE, 21.0f, 168.0f, 0.0f, 0.0f },

    // deprecated (still served)
    { "gpt-5.4-nano", "GPT-5.4 nano", PROV_OPENAI, EK_OPENAI, NONE_TO_XHIGH, EFF_NONE, CTX_400K, OUT_128K, DEF_OUT, OLD | MF_APPLY_PATCH, 0.2f, 1.25f, 0.02f, 0.0f },
    { "gpt-5.3-codex", "GPT-5.3-Codex", PROV_OPENAI, EK_OPENAI, LOW_TO_XHIGH, EFF_MEDIUM, CTX_400K, OUT_128K, DEF_OUT, OLD, 1.75f, 14.0f, 0.175f, 0.0f },
    { "gpt-5.1", "GPT-5.1", PROV_OPENAI, EK_OPENAI, NONE_TO_HIGH, EFF_NONE, CTX_400K, OUT_128K, DEF_OUT, OLD | MF_APPLY_PATCH, 1.25f, 10.0f, 0.125f, 0.0f },
    { "gpt-5", "GPT-5", PROV_OPENAI, EK_OPENAI, MINIMAL_TO_HIGH, EFF_MEDIUM, CTX_400K, OUT_128K, DEF_OUT, OLD, 1.25f, 10.0f, 0.125f, 0.0f },
    { "gpt-5-mini", "GPT-5 mini", PROV_OPENAI, EK_OPENAI, MINIMAL_TO_HIGH, EFF_MEDIUM, CTX_400K, OUT_128K, DEF_OUT, OLD, 0.25f, 2.0f, 0.025f, 0.0f },
    { "gpt-5-nano", "GPT-5 nano", PROV_OPENAI, EK_OPENAI, MINIMAL_TO_HIGH, EFF_MEDIUM, CTX_400K, OUT_128K, DEF_OUT, OLD, 0.05f, 0.4f, 0.005f, 0.0f },
    { "gpt-5-pro", "GPT-5 pro", PROV_OPENAI, EK_OPENAI, bit(EFF_HIGH), EFF_HIGH, CTX_400K, 272000, DEF_OUT, OLD, 15.0f, 120.0f, 0.0f, 0.0f },
    { "o3", "o3", PROV_OPENAI, EK_OPENAI, LOW_TO_HIGH, EFF_MEDIUM, 200000, 100000, DEF_OUT, OLD, 2.0f, 8.0f, 0.5f, 0.0f },
    { "o3-pro", "o3-pro", PROV_OPENAI, EK_OPENAI, LOW_TO_HIGH, EFF_MEDIUM, 200000, 100000, DEF_OUT, OLD, 20.0f, 80.0f, 0.0f, 0.0f },
    { "gpt-4.1", "GPT-4.1", PROV_OPENAI, EK_NONE, 0, EFF_DEFAULT, 1047576, 32768, 32768, OLD, 2.0f, 8.0f, 0.5f, 0.0f },
    { "gpt-4.1-mini", "GPT-4.1 mini", PROV_OPENAI, EK_NONE, 0, EFF_DEFAULT, 1047576, 32768, 32768, OLD, 0.4f, 1.6f, 0.1f, 0.0f },
    { "gpt-4o", "GPT-4o", PROV_OPENAI, EK_NONE, 0, EFF_DEFAULT, 128000, 16384, 16384, OLD, 2.5f, 10.0f, 1.25f, 0.0f },
    { "gpt-4o-mini", "GPT-4o mini", PROV_OPENAI, EK_NONE, 0, EFF_DEFAULT, 128000, 16384, 16384, OLD, 0.15f, 0.6f, 0.075f, 0.0f },
};

}  // namespace

MODELS_REGISTER(s_openai_models);
