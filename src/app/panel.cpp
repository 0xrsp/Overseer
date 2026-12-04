// Panel / hook registries (app/panel.h). Registration order = static initialization order (unspecified across
// files), so the View menu sorts by title instead of relying on it.
#include "app/panel.h"
#include "imgui.h"
#include <string.h>

static PanelReg* s_panels;
static HookReg* s_hooks;

void panel_register(PanelReg* r) {
    PanelReg** p = &s_panels;     // keep sorted by title
    while (*p && strcmp((*p)->title, r->title) < 0) p = &(*p)->next;
    r->next = *p;
    *p = r;
}

PanelReg* panel_first() { return s_panels; }

PanelReg* panel_find(const char* title) {
    for (PanelReg* p = s_panels; p; p = p->next)
        if (!strcmp(p->title, title)) return p;
    return nullptr;
}

void panel_focus(const char* title) {
    if (PanelReg* p = panel_find(title)) {
        p->open = true;
        ImGui::SetWindowFocus(p->title);
    }
}

void hook_register(HookReg* r) {
    r->next = s_hooks;
    s_hooks = r;
}

void hooks_run(u8 kind) {
    for (HookReg* h = s_hooks; h; h = h->next)
        if (h->kind == kind) h->fn();
}
