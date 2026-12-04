#pragma once
// Cost estimate of one response from the capability table's prices (USD per Mtok → micro-USD per token).
#include "llm/transcript.h"

u64 cost_micro_usd(u8 provider, const char* model, const Usage* u);
void usage_accumulate(Usage* total, const Usage* u);
