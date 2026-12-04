#include "llm/models.h"
#include "llm/provider.h"
#include <string.h>

static ModelTable* s_tables;
static const ProviderAdapter* s_adapters[PROV_COUNT];

void models_register(ModelTable* t) {
    t->next = s_tables;
    s_tables = t;
}

void provider_register(const ProviderAdapter* a) {
    if (a && a->provider < PROV_COUNT) s_adapters[a->provider] = a;
}

const ProviderAdapter* provider_adapter(u8 provider) { return provider < PROV_COUNT ? s_adapters[provider] : nullptr; }

bool provider_base_url(const ProviderAdapter* a, const char* configured, char* out, u32 cap) {
    if (!cap) return false;
    out[0] = 0;
    const char* base = configured && configured[0] ? configured : (a && a->default_base_url ? a->default_base_url : "");
    size_t n = strlen(base);
    if (n >= cap) return false;
    memcpy(out, base, n + 1);
    while (n && out[n - 1] == '/') out[--n] = 0;
    if (a && a->resolve_base && !a->resolve_base(out, cap)) {
        out[0] = 0;
        return false;
    }
    return true;
}

const ModelCaps* model_find(u8 provider, const char* id) {
    if (!id || !id[0]) return nullptr;
    const ModelCaps* best = nullptr;
    size_t best_len = 0;
    for (ModelTable* t = s_tables; t; t = t->next) {
        for (u32 i = 0; i < t->count; ++i) {
            const ModelCaps* m = &t->rows[i];
            if (m->provider != provider) continue;
            const size_t n = strlen(m->id);
            if (!strcmp(m->id, id)) return m;
            if (n > best_len && !strncmp(m->id, id, n) && (id[n] == '-' || id[n] == '@')) {
                best = m;
                best_len = n;
            }
        }
    }
    return best;
}

u32 model_list(u8 provider, const ModelCaps** out, u32 cap) {
    u32 n = 0;
    for (int pass = 0; pass < 2; ++pass)
        for (ModelTable* t = s_tables; t; t = t->next)
            for (u32 i = 0; i < t->count && n < cap; ++i) {
                const ModelCaps* m = &t->rows[i];
                if (m->provider == provider && ((m->flags & MF_DEPRECATED) != 0) == (pass == 1)) out[n++] = m;
            }
    return n;
}

const ModelCaps* model_caps(u8 provider, const char* id, ModelCaps* scratch) {
    if (const ModelCaps* m = model_find(provider, id)) return m;
    memset(scratch, 0, sizeof(*scratch));
    scratch->id = id ? id : "";
    scratch->name = scratch->id;
    scratch->provider = provider;
    scratch->flags = MF_FROM_API;
    scratch->context = 128000;
    scratch->max_output = 32000;
    scratch->default_output = 16000;
    switch (provider) {
        case PROV_ANTHROPIC:
            scratch->effort_kind = EK_ANTHROPIC;
            scratch->effort_mask = effort_bit(EFF_LOW) | effort_bit(EFF_MEDIUM) | effort_bit(EFF_HIGH);
            scratch->effort_default = EFF_HIGH;
            scratch->flags |= MF_IMAGES | MF_PDF;
            break;
        case PROV_OPENAI:
            scratch->effort_kind = EK_OPENAI;
            scratch->effort_mask = effort_bit(EFF_LOW) | effort_bit(EFF_MEDIUM) | effort_bit(EFF_HIGH);
            scratch->effort_default = EFF_MEDIUM;
            scratch->flags |= MF_IMAGES;
            break;
        case PROV_GOOGLE:
            scratch->effort_kind = EK_GEMINI_LEVEL;
            scratch->effort_mask = effort_bit(EFF_LOW) | effort_bit(EFF_HIGH);
            scratch->effort_default = EFF_HIGH;
            scratch->flags |= MF_IMAGES | MF_PDF;
            break;
        default:
            scratch->effort_kind = EK_NONE;
            break;
    }
    return scratch;
}

u8 model_effort(const ModelCaps* m, u8 want) {
    if (want == EFF_DEFAULT || !m || !m->effort_mask) return EFF_DEFAULT;
    if (m->effort_mask & effort_bit(want)) return want;
    for (u8 d = 1; d < EFF_COUNT; ++d) {        // nearest, preferring the higher one on ties
        if (want + d < EFF_COUNT && (m->effort_mask & effort_bit((u8)(want + d)))) return (u8)(want + d);
        if (want >= d && (m->effort_mask & effort_bit((u8)(want - d)))) return (u8)(want - d);
    }
    return EFF_DEFAULT;
}
