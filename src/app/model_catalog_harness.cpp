// Model catalog of harness accounts (app/harness_ui.h): the models / thought levels the agent advertised at the
// account's last session/new (agent/harness.h cache), as synthesized ModelCaps rows (the agent's "default" model
// value left out: the app always picks a concrete one, Settings → Models). Rebuilt at most once per frame
// so entry pointers handed out during a frame keep their content.
#include "agent/harness.h"
#include "app/harness_ui.h"
#include "app/state.h"
#include "core/str.h"
#include "imgui.h"
#include <string.h>

namespace {

constexpr u32 SLOTS = 8;

struct HarnessSlot {
    u32 account;
    i32 frame;                  // ImGui frame of the last rebuild
    u64 stamp;                  // options.updated_ms of the last rebuild
    bool known;
    u32 count;
    ModelCaps caps[HARNESS_MAX_MODELS];
    CatalogEntry entries[HARNESS_MAX_MODELS];
    HarnessOptions opts;
};

HarnessSlot s_slots[SLOTS];
u32 s_next;

HarnessSlot* slot_for(u32 account) {
    for (HarnessSlot& s : s_slots)
        if (s.account == account) return &s;
    HarnessSlot* s = &s_slots[s_next++ % SLOTS];
    memset(s, 0, sizeof(*s));
    s->account = account;
    s->frame = -1;
    return s;
}

void rebuild(HarnessSlot* s) {
    const HarnessOptions* o = &s->opts;
    const u8 eff_default = harness_effort_from_value(o->effort);
    s->count = 0;
    // The agent's current model first, then the others in its order.
    for (u32 pass = 0; pass < 2; ++pass) {
        for (u32 i = 0; i < o->model_count && s->count < HARNESS_MAX_MODELS; ++i) {
            const bool current = !strcmp(o->models[i].id, o->model);
            if (current != (pass == 0)) continue;
            // Claude Code's "default" ("Default (recommended)") isn't a model: sessions always name one.
            if (!strcmp(o->models[i].id, "default")) continue;
            ModelCaps* c = &s->caps[s->count];
            memset(c, 0, sizeof(*c));
            c->id = o->models[i].id;
            c->name = o->models[i].name[0] ? o->models[i].name : o->models[i].id;
            c->provider = PROV_HARNESS;
            c->effort_mask = o->effort_mask;
            c->effort_kind = o->effort_mask ? EK_ANTHROPIC : EK_NONE;
            c->effort_default = eff_default < EFF_COUNT ? eff_default : (u8)EFF_DEFAULT;
            c->flags = MF_FROM_API;
            s->entries[s->count].caps = c;
            s->entries[s->count].listed = true;
            ++s->count;
        }
    }
}

HarnessSlot* refresh(u32 account_id) {
    const Account* a = acct_find((const AcctTable*)&g_accounts, account_id);
    if (!a || a->kind != ACCT_HARNESS) return nullptr;
    HarnessSlot* s = slot_for(account_id);
    const i32 frame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -2;
    if (s->frame == frame && frame >= 0) return s;
    s->frame = frame;
    HarnessOptions* fresh = (HarnessOptions*)ImGui::MemAlloc(sizeof(HarnessOptions));
    if (!fresh) return s;
    s->known = harness_options(account_id, fresh);
    if (!s->known) s->count = 0;
    else if (fresh->updated_ms != s->stamp || !s->count) {
        s->opts = *fresh;
        s->stamp = fresh->updated_ms;
        rebuild(s);
    }
    ImGui::MemFree(fresh);
    return s;
}

}  // namespace

u32 catalog_harness_models(u32 account_id, CatalogEntry* out, u32 cap) {
    HarnessSlot* s = refresh(account_id);
    if (!s) return 0;
    const u32 n = s->count < cap ? s->count : cap;
    memcpy(out, s->entries, n * sizeof(CatalogEntry));
    return n;
}

const char* catalog_harness_hint(u32 account_id) {
    HarnessSlot* s = refresh(account_id);
    if (!s) return "";
    if (!s->known) return "The agent lists its models once a session of this account has started: send a first message.";
    if (!s->count) return "The agent doesn't offer a model choice.";
    return "";
}

u8 catalog_harness_effort_mask(u32 account_id) {
    HarnessSlot* s = refresh(account_id);
    return s && s->known ? s->opts.effort_mask : 0;
}

void catalog_harness_effort_name(u32 account_id, const char* value, char* out, u32 cap) {
    out[0] = 0;
    HarnessSlot* s = refresh(account_id);
    if (!s || !s->known) return;
    if (!value) value = s->opts.effort;
    if (!value[0]) return;
    for (u32 i = 0; i < s->opts.effort_count; ++i)
        if (!strcmp(s->opts.efforts[i].id, value)) {
            str_copy(out, cap, s->opts.efforts[i].name[0] ? s->opts.efforts[i].name : value);
            return;
        }
    str_copy(out, cap, value);
}

u32 catalog_harness_modes(u32 account_id, char (*ids)[128], char (*names)[128], u32 cap) {
    HarnessSlot* s = refresh(account_id);
    if (!s || !s->known) return 0;
    u32 n = 0;
    for (; n < s->opts.mode_count && n < cap; ++n) {
        str_copy(ids[n], 128, s->opts.modes[n].id);
        str_copy(names[n], 128, s->opts.modes[n].name);
    }
    return n;
}
