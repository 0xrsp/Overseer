// Claude models (platform.claude.com docs read 2026-12-04: models overview, effort, thinking, prompt caching
// pricing, model deprecations). Prices: USD / Mtok base input, output, cache hit, 5-minute cache write (Haiku 5.5:
// prompts up to 100k tokens).
//
// Effort: output_config.effort low / medium / high, xhigh and max where listed; effort_default is the API's default.
// EFF_NONE is in effort_mask only where thinking can be turned off, and the request writer sends
// thinking {type: "disabled"} for rows with MF_THINKING_OFF and {type: "between_tools"} (Claude Sonnet 5.5, the
// only model taking it) for the others; both are only accepted at effort high or below, so EFF_NONE leaves effort at
// the default. Claude 4.5 rows are manual extended thinking (anthropic_request.cpp maps effort to budget_tokens).
// Limited-availability Mythos models are listed: the model list endpoint shows them only to organizations with
// access.
#include "llm/models.h"

namespace {

constexpr u8 E_LMH = effort_bit(EFF_LOW) | effort_bit(EFF_MEDIUM) | effort_bit(EFF_HIGH);
constexpr u8 E_ALL = E_LMH | effort_bit(EFF_XHIGH) | effort_bit(EFF_MAX);      // low .. max
constexpr u8 E_NOX = E_LMH | effort_bit(EFF_MAX);                              // no xhigh (4.6 models)
constexpr u8 E_OFF = effort_bit(EFF_NONE);
constexpr u16 F_BASE = MF_IMAGES | MF_PDF | MF_WEB_SEARCH;
constexpr u32 CTX_1M = 1000000, CTX_200K = 200000;
constexpr u32 OUT_128K = 128000, OUT_64K = 64000;

const ModelCaps s_anthropic_models[] = {
    // id                   name                 provider        kind          mask           default     context   max_out   default  flags                                   in     out    read   write
    { "claude-fable-5-2",  "Claude Fable 5.2",  PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL,         EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE,                                 8.0f,  40.0f, 0.20f, 10.0f },
    { "claude-opus-5-5",   "Claude Opus 5.5",   PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL,         EFF_MEDIUM, CTX_1M,   OUT_128K, 64000,   F_BASE,                                 4.0f,  20.0f, 0.20f, 5.0f },
    { "claude-sonnet-5-5", "Claude Sonnet 5.5", PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL | E_OFF, EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE,                                 2.0f,  10.0f, 0.10f, 2.5f },
    { "claude-haiku-5-5",  "Claude Haiku 5.5",  PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL | E_OFF, EFF_MEDIUM, CTX_1M,   OUT_128K, 64000,   F_BASE | MF_THINKING_OFF,               0.10f, 0.50f, 0.01f, 0.125f },
    { "claude-mythos-5-2", "Claude Mythos 5.2", PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL,         EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE,                                 8.0f,  40.0f, 0.20f, 10.0f },
    { "claude-fable-5-1",  "Claude Fable 5.1",  PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL,         EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE,                                 10.0f, 50.0f, 0.25f, 12.5f },
    { "claude-mythos-5-1", "Claude Mythos 5.1", PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL,         EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE,                                 10.0f, 50.0f, 0.25f, 12.5f },
    { "claude-fable-5",    "Claude Fable 5",    PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL,         EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE,                                 10.0f, 50.0f, 1.0f,  12.5f },
    { "claude-mythos-5",   "Claude Mythos 5",   PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL,         EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE,                                 10.0f, 50.0f, 1.0f,  12.5f },
    { "claude-opus-5",     "Claude Opus 5",     PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL | E_OFF, EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE | MF_THINKING_OFF,               5.0f,  25.0f, 0.50f, 6.25f },
    { "claude-sonnet-5",   "Claude Sonnet 5",   PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL | E_OFF, EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE | MF_THINKING_OFF,               2.0f,  10.0f, 0.20f, 2.5f },
    { "claude-opus-4-8",   "Claude Opus 4.8",   PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL | E_OFF, EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE | MF_THINKING_OFF,               5.0f,  25.0f, 0.50f, 6.25f },
    { "claude-opus-4-7",   "Claude Opus 4.7",   PROV_ANTHROPIC, EK_ANTHROPIC, E_ALL | E_OFF, EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE | MF_THINKING_OFF,               5.0f,  25.0f, 0.50f, 6.25f },
    { "claude-opus-4-6",   "Claude Opus 4.6",   PROV_ANTHROPIC, EK_ANTHROPIC, E_NOX | E_OFF, EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE | MF_THINKING_OFF,               5.0f,  25.0f, 0.50f, 6.25f },
    { "claude-sonnet-4-6", "Claude Sonnet 4.6", PROV_ANTHROPIC, EK_ANTHROPIC, E_NOX | E_OFF, EFF_HIGH,   CTX_1M,   OUT_128K, 64000,   F_BASE | MF_THINKING_OFF,               3.0f,  15.0f, 0.30f, 3.75f },
    // Manual extended thinking; Haiku 4.5 takes no effort parameter (its levels only pick a thinking budget).
    { "claude-haiku-4-5",  "Claude Haiku 4.5",  PROV_ANTHROPIC, EK_ANTHROPIC, E_LMH | E_OFF, EFF_NONE,   CTX_200K, OUT_64K,  32000,   F_BASE | MF_THINKING_OFF,               1.0f,  5.0f,  0.10f, 1.25f },
    { "claude-opus-4-5",   "Claude Opus 4.5",   PROV_ANTHROPIC, EK_ANTHROPIC, E_LMH | E_OFF, EFF_HIGH,   CTX_200K, OUT_64K,  32000,   F_BASE | MF_THINKING_OFF | MF_DEPRECATED, 5.0f, 25.0f, 0.50f, 6.25f },
};

}  // namespace

MODELS_REGISTER(s_anthropic_models);
