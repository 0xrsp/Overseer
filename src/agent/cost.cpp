#include "agent/cost.h"
#include "llm/models.h"

// price is USD per million tokens, so tokens * price is micro-USD.
static u64 part_cost(u64 tokens, f32 price) {
    if (!tokens || price <= 0.0f) return 0;
    const f64 v = (f64)tokens * (f64)price;
    return v > 1e18 ? (u64)1e18 : (u64)(v + 0.5);
}

u64 cost_micro_usd(u8 provider, const char* model, const Usage* u) {
    if (!model || !model[0]) return 0;
    const ModelCaps* m = model_find(provider, model);
    if (!m) return 0;
    return part_cost(u->input, m->price_in) + part_cost(u->output, m->price_out) +
           part_cost(u->cache_read, m->price_cache_read) + part_cost(u->cache_write, m->price_cache_write);
}

void usage_accumulate(Usage* t, const Usage* u) {
    t->input += u->input;
    t->output += u->output;
    t->cache_read += u->cache_read;
    t->cache_write += u->cache_write;
    t->reasoning += u->reasoning;
}
