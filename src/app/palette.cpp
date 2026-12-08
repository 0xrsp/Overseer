// Command palette (app/palette.h): the command and source registries, the item list built when it opens, and its
// window (search box over a list, keyboard first).
#include "app/palette.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "text/palette_match.h"
#include "zc/str.h"
#include "zc/vec.h"
#include "imgui_internal.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

constexpr u32 PAL_ITEMS_MAX = 20000;
constexpr u32 PAL_MRU = 8;                  // recently picked items listed first
constexpr u32 PAL_ROWS_SHOWN = 12;

struct PaletteSink {
    Vec<PaletteItem> items;
};

namespace {

struct Hit {
    u32 item;
    i32 score;
    i32 mru;                                // position in the recent list, -1 = not recent
};

struct MruKey {                             // an item across openings and restarts (mru_id)
    u8 kind;
    char a[32];
    char id[160];
};

struct PaletteUi {
    bool open;
    bool focus_in;
    u32 frames;                             // drawn since it opened
    char query[128];
    PaletteSink sink;
    Vec<Hit> hits;
    i32 sel;
    bool scroll_sel;
    ImVec2 last_mouse;
    f32 keys_em;                            // the shortcut column: the widest shortcut in font sizes, < 0 = not measured yet
    MruKey mru[PAL_MRU];
    u32 mru_count;
};

}  // namespace

static PaletteUi s_ui;
static CommandReg* s_cmds;
static CommandReg** s_cmds_tail = &s_cmds;
static PaletteSourceReg* s_sources;

// ---- registries ------------------------------------------------------------------------------------------------

void command_register(CommandReg* c) {
    c->next = nullptr;
    *s_cmds_tail = c;
    s_cmds_tail = &c->next;
}

CommandReg* command_first() { return s_cmds; }

bool menu_command(const CommandReg* c, const char* label, bool checked) {
    const bool enabled = !c->enabled || c->enabled();
    if (!ImGui::MenuItem(label ? label : c->label, c->shortcut, checked, enabled)) return false;
    c->run();
    return true;
}

void palette_source_register(PaletteSourceReg* r) {
    r->next = s_sources;
    s_sources = r;
}

PaletteItem* palette_add(PaletteSink* out, u8 kind, const char* label, PaletteRun run) {
    if (!out || out->items.count >= PAL_ITEMS_MAX) return nullptr;
    PaletteItem* it = vec_push(&out->items);
    if (!it) return nullptr;
    it->kind = kind < PAL_KIND_COUNT ? kind : (u8)PAL_COMMAND;
    it->run = run;
    str_copy(it->label, sizeof(it->label), label ? label : "");
    return it;
}

// ---- the item list -----------------------------------------------------------------------------------------------

static void run_command(const PaletteItem* it) {
    const CommandReg* c = (const CommandReg*)it->p;
    if (c && (!c->enabled || c->enabled())) c->run();
}

static int menu_rank(const char* m) {
    static const char* const ORDER[] = { "File", "View", "Help" };
    for (int i = 0; i < 3; ++i)
        if (m && !strcmp(m, ORDER[i])) return i;
    return 3;
}

static int cmp_commands(const void* a, const void* b) {
    const CommandReg* x = *(const CommandReg* const*)a;
    const CommandReg* y = *(const CommandReg* const*)b;
    const int rx = menu_rank(x->menu), ry = menu_rank(y->menu);
    if (rx != ry) return rx - ry;
    return _stricmp(x->label, y->label);
}

static void gather() {
    s_ui.sink.items.count = 0;
    CommandReg* list[512];
    u32 n = 0;
    for (CommandReg* c = s_cmds; c && n < ARRAY_COUNT(list); c = c->next) list[n++] = c;
    qsort(list, n, sizeof(list[0]), cmp_commands);
    for (u32 i = 0; i < n; ++i) {
        PaletteItem* it = palette_add(&s_ui.sink, PAL_COMMAND, list[i]->label, run_command);
        if (!it) break;
        str_copy(it->detail, sizeof(it->detail), list[i]->menu);
        if (list[i]->shortcut) str_copy(it->shortcut, sizeof(it->shortcut), list[i]->shortcut);
        it->keywords = list[i]->keywords;
        it->p = list[i];
        it->disabled = list[i]->enabled && !list[i]->enabled();
    }
    for (PaletteSourceReg* r = s_sources; r; r = r->next) r->fn(&s_ui.sink);
}

// What identifies an item besides its kind and first argument: the second argument when it has one (a chat's session
// id, a setting's row, a panel's title), else its label. So a renamed chat stays the same recent pick.
static const char* mru_id(const PaletteItem* it) { return it->b[0] ? it->b : it->label; }

static i32 mru_index(const PaletteItem* it) {
    const char* id = mru_id(it);
    for (u32 i = 0; i < s_ui.mru_count; ++i) {
        const MruKey* k = &s_ui.mru[i];
        if (k->kind == it->kind && !strcmp(k->a, it->a) && !strcmp(k->id, id)) return (i32)i;
    }
    return -1;
}

static void mru_push(const PaletteItem* it) {
    MruKey k = {};
    k.kind = it->kind;
    str_copy(k.a, sizeof(k.a), it->a);
    str_copy(k.id, sizeof(k.id), mru_id(it));
    i32 at = mru_index(it);
    if (at < 0) at = (i32)(s_ui.mru_count < PAL_MRU ? s_ui.mru_count++ : PAL_MRU - 1);
    for (i32 i = at; i > 0; --i) s_ui.mru[i] = s_ui.mru[i - 1];
    s_ui.mru[0] = k;
    ImGui::MarkIniSettingsDirty();
}

// Recent picks live in layout.ini beside the shell layout (none with --ini none), newest first:
//   [AdePalette][Recent]  Item=<kind>|<a>|<id>
// Entries whose fields can't round-trip (a '|' in `a`, a line break anywhere) aren't written.
static void* recent_ini_open(ImGuiContext*, ImGuiSettingsHandler*, const char* name) {
    if (strcmp(name, "Recent")) return nullptr;
    s_ui.mru_count = 0;
    return (void*)&s_ui.mru;
}

static void recent_ini_line(ImGuiContext*, ImGuiSettingsHandler*, void*, const char* line) {
    if (strncmp(line, "Item=", 5) || s_ui.mru_count >= PAL_MRU) return;
    char* end = nullptr;
    const unsigned long kind = strtoul(line + 5, &end, 10);
    if (end == line + 5 || *end != '|' || kind >= PAL_KIND_COUNT) return;
    const char* a = end + 1;
    const char* bar = strchr(a, '|');
    if (!bar) return;
    const char* id = bar + 1;
    const u32 id_len = (u32)strcspn(id, "\r\n");
    if (!id_len) return;
    MruKey* k = &s_ui.mru[s_ui.mru_count++];
    *k = {};
    k->kind = (u8)kind;
    str_copy_n(k->a, sizeof(k->a), a, (u32)(bar - a));
    str_copy_n(k->id, sizeof(k->id), id, id_len);
}

static void recent_ini_write(ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* buf) {
    buf->appendf("[%s][Recent]\n", h->TypeName);
    for (u32 i = 0; i < s_ui.mru_count; ++i) {
        const MruKey* k = &s_ui.mru[i];
        if (strpbrk(k->a, "|\r\n") || strpbrk(k->id, "\r\n") || !k->id[0]) continue;
        buf->appendf("Item=%u|%s|%s\n", (unsigned)k->kind, k->a, k->id);
    }
    buf->append("\n");
}

APP_HOOK(palette_recent_init, HOOK_INIT) {      // before the first frame reads the ini
    ImGuiSettingsHandler h;
    h.TypeName = "AdePalette";
    h.TypeHash = ImHashStr("AdePalette");
    h.ReadOpenFn = recent_ini_open;
    h.ReadLineFn = recent_ini_line;
    h.WriteAllFn = recent_ini_write;
    ImGui::AddSettingsHandler(&h);
}

// What a query matches besides the label: the detail (group, project, settings page) and the keywords.
static void item_extra(const PaletteItem* it, char* out, u32 cap) {
    snprintf(out, cap, "%s %s", it->detail, it->keywords ? it->keywords : "");
}

static int cmp_hits(const void* a, const void* b) {
    const Hit* x = (const Hit*)a;
    const Hit* y = (const Hit*)b;
    if (x->score != y->score) return x->score > y->score ? -1 : 1;
    const PaletteItem* ix = &s_ui.sink.items.data[x->item];
    const PaletteItem* iy = &s_ui.sink.items.data[y->item];
    if (ix->kind != iy->kind) return ix->kind < iy->kind ? -1 : 1;
    return x->item < y->item ? -1 : x->item > y->item ? 1 : 0;
}

static void refilter() {
    s_ui.hits.count = 0;
    bool empty = true;
    for (const char* q = s_ui.query; *q; ++q)
        if (*q != ' ' && *q != '\t') empty = false;
    char extra[512];
    for (u32 i = 0; i < s_ui.sink.items.count; ++i) {
        const PaletteItem* it = &s_ui.sink.items.data[i];
        Hit h = { i, 0, mru_index(it) };
        if (!empty) {
            item_extra(it, extra, sizeof(extra));
            h.score = pal_score(it->label, extra, s_ui.query, nullptr);
            if (h.score < 0) continue;
            if (h.mru >= 0) h.score += 24 - h.mru * 2;        // a recent pick wins close calls
        } else if (h.mru >= 0) {
            h.score = 1000 - h.mru;                             // empty query: recent picks first
        }
        if (!vec_push(&s_ui.hits, h)) break;
    }
    qsort(s_ui.hits.data, s_ui.hits.count, sizeof(Hit), cmp_hits);
    s_ui.sel = s_ui.hits.count ? 0 : -1;
    s_ui.scroll_sel = true;
}

// ---- open / close ------------------------------------------------------------------------------------------------

void palette_open() {
    if (!s_ui.open) {
        gather();
        s_ui.query[0] = 0;
        refilter();
        s_ui.open = true;
        s_ui.frames = 0;
        s_ui.last_mouse = ImGui::GetIO().MousePos;
        s_ui.keys_em = -1.0f;
    }
    s_ui.focus_in = true;
}

static void palette_close() {
    s_ui.open = false;
    vec_free(&s_ui.sink.items);
    vec_free(&s_ui.hits);
}

void palette_toggle() {
    if (s_ui.open) palette_close();
    else palette_open();
}

bool palette_is_open() { return s_ui.open; }

COMMAND(cmd_palette, "View", "Command palette\xE2\x80\xA6", "Ctrl+Shift+P", "search everywhere find run go to anything") { palette_open(); }

APP_HOOK(palette_menu, HOOK_MENU) {
    if (!ImGui::BeginMenu("View")) return;
    MENU_COMMAND(cmd_palette);
    ImGui::Separator();
    ImGui::EndMenu();
}

// ---- the window --------------------------------------------------------------------------------------------------

static const char* kind_icon(u8 kind) {
    switch (kind) {
        case PAL_VIEW: return ICON_DOCK_RIGHT;
        case PAL_SETTING: return ICON_SETTINGS;
        case PAL_CHAT: return ICON_CHAT;
        case PAL_PROJECT: return ICON_FOLDER;
        case PAL_ACCOUNT: return ICON_PERSON;
        default: return ICON_BOLT;
    }
}

// Label with the matched bytes in the accent color, clipped at x_max. Runs end on UTF-8 boundaries only.
static void draw_label(ImDrawList* dl, ImVec2 pos, f32 x_max, const PaletteItem* it, ImU32 ink, ImU32 hit_ink) {
    const f32 fs = ImGui::GetFontSize();
    u8 hl[PAL_HL_MAX];
    bool any = false;
    if (s_ui.query[0]) {
        char extra[512];
        item_extra(it, extra, sizeof(extra));
        any = pal_score(it->label, extra, s_ui.query, hl) >= 0;
    }
    dl->PushClipRect(ImVec2(pos.x, pos.y - fs), ImVec2(x_max, pos.y + fs * 2.0f), true);
    const char* s = it->label;
    const u32 len = (u32)strlen(s);
    u32 i = 0;
    f32 x = pos.x;
    while (i < len && x < x_max) {
        const bool on = any && i < PAL_HL_MAX && hl[i];
        u32 j = i + 1;
        for (;;) {
            while (j < len && ((u8)s[j] & 0xC0) == 0x80) ++j;
            if (j >= len || (any && j < PAL_HL_MAX && hl[j]) != on) break;
            ++j;
        }
        ImFont* font = on ? g_fonts.bold : g_fonts.regular;
        dl->AddText(font, fs, ImVec2(x, pos.y), on ? hit_ink : ink, s + i, s + j);
        x += text_width(font, fs, s + i, s + j);
        i = j;
    }
    dl->PopClipRect();
}

// One row; true when clicked.
static bool draw_row(u32 index, f32 row_h) {
    const PaletteItem* it = &s_ui.sink.items.data[s_ui.hits.data[index].item];
    const f32 fs = ImGui::GetFontSize();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    const ImVec2 b(a.x + w, a.y + row_h);
    ImGui::PushID((int)index);
    const bool clicked = ImGui::InvisibleButton("##row", ImVec2(w, row_h));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    // The mouse selects a row only when it moves, so a still mouse doesn't fight the arrow keys.
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (hovered && (mouse.x != s_ui.last_mouse.x || mouse.y != s_ui.last_mouse.y)) s_ui.sel = (i32)index;
    const bool sel = s_ui.sel == (i32)index;
    if (sel) dl->AddRectFilled(a, b, col32(theme_is_dark() ? theme_mix(g_pal.container_high, g_pal.on_surface, 0.10f)
                                                           : theme_mix(g_pal.container_high, g_pal.on_surface, 0.07f)),
                               ImGui::GetStyle().FrameRounding);

    const f32 alpha = it->disabled ? 0.45f : 1.0f;
    const f32 ty = px(a.y + (row_h - fs) * 0.5f);
    const f32 pad = px(fs * 0.6f);
    ui_icon(dl, ImVec2(a.x + pad + fs * 0.5f, a.y + row_h * 0.5f), it->icon ? it->icon : kind_icon(it->kind), px(fs * 0.95f),
            col32(sel ? g_pal.primary : g_pal.on_surface_variant, alpha));

    // Right to left: shortcut, detail, then the label gets what is left.
    f32 right = b.x - pad;
    if (it->shortcut[0]) {
        const f32 sw = text_width(g_fonts.regular, fs, it->shortcut, nullptr);
        dl->AddText(g_fonts.regular, fs, ImVec2(right - sw, ty), col32(g_pal.on_surface_variant, alpha), it->shortcut);
    }
    if (s_ui.keys_em > 0.0f) right -= px(s_ui.keys_em * fs) + px(fs * 1.2f);
    const f32 label_x = a.x + pad + fs * 1.6f;
    const f32 label_w = text_width(g_fonts.regular, fs, it->label, nullptr);
    if (it->detail[0]) {
        // The detail yields to the label: it keeps at least 40 % of the room and is cut from the left otherwise.
        const f32 room = right - label_x;
        const f32 dw = text_width(g_fonts.regular, fs, it->detail, nullptr);
        const f32 dmax = fmaxf(room * 0.4f, room - label_w - fs * 1.5f);
        const f32 shown = fminf(dw, fmaxf(0.0f, dmax));
        if (shown > fs) {
            dl->PushClipRect(ImVec2(right - shown, a.y), ImVec2(right, b.y), true);
            dl->AddText(g_fonts.regular, fs, ImVec2(right - dw, ty), col32(g_pal.outline, alpha), it->detail);
            dl->PopClipRect();
            right -= shown + px(fs * 1.0f);
        }
    }
    draw_label(dl, ImVec2(label_x, ty), right, it, col32(g_pal.on_surface, alpha), col32(g_pal.primary, alpha));
    if (hovered && !sel) ui_hot_rect(dl, a, b);
    return clicked;
}

static bool key(ImGuiKey k, bool repeat) {
    if (!ImGui::IsKeyPressed(k, repeat)) return false;
    ImGui::SetKeyOwner(k, ImGui::GetID("##palette_keys"), ImGuiInputFlags_LockThisFrame);
    return true;
}

// Dev: ADE_PALETTE=<query>[;run] opens the palette at start with that query (and runs the top row).
static bool s_env_run;

static void open_from_env() {
    char v[160];
    const DWORD n = GetEnvironmentVariableA("ADE_PALETTE", v, sizeof(v));
    if (!n || n >= sizeof(v)) return;
    char* opt = strchr(v, ';');
    if (opt) *opt++ = 0;
    palette_open();
    str_copy(s_ui.query, sizeof(s_ui.query), v);
    refilter();
    s_env_run = opt && !strcmp(opt, "run");
}

APP_HOOK(palette_frame, HOOK_FRAME) {
    static bool s_started;
    if (!s_started) {
        s_started = true;
        open_from_env();
    }
    if (!s_ui.open) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImGuiIO& io = ImGui::GetIO();
    const f32 fs = ImGui::GetFontSize();
    const f32 w = fminf(floorf(fs * 46.0f), vp->Size.x - fs * 2.0f);
    // Centered as if the list were full (search box, PAL_ROWS_SHOWN rows, footer), so the top stays put while the
    // results shrink and grow; never over the title bar.
    const f32 full_h = fs * (1.85f * (f32)PAL_ROWS_SHOWN + 5.0f);
    const f32 top = fmaxf(px(fs * 2.1f) + px(fs * 0.4f), px((vp->Size.y - full_h) * 0.5f));
    ImGui::SetNextWindowPos(ImVec2(px(vp->Pos.x + (vp->Size.x - w) * 0.5f), vp->Pos.y + top));
    ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0.0f), ImVec2(w, vp->Size.y * 0.8f));
    if (s_ui.focus_in || s_ui.frames < 2) ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, g_pal.container_high);
    ImGui::PushStyleColor(ImGuiCol_Border, g_pal.outline_variant);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, px(fs * 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(fs * 0.45f), px(fs * 0.45f)));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNavInputs;
    const bool shown = ImGui::Begin("##ade_palette", nullptr, flags);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
    if (!shown) {
        ImGui::End();
        return;
    }
    ++s_ui.frames;
    // Closes when something else takes the focus (a click elsewhere), after the frames it needed to get it.
    if (s_ui.frames > 2 && !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        ImGui::End();
        palette_close();
        return;
    }

    i32 pick = -1;
    bool close = false;
    i32 move = 0;
    if (!io.KeyCtrl && !io.KeyAlt) {
        if (key(ImGuiKey_Escape, false)) close = true;
        else if (key(ImGuiKey_DownArrow, true)) move = 1;
        else if (key(ImGuiKey_UpArrow, true)) move = -1;
        else if (key(ImGuiKey_PageDown, true)) move = (i32)PAL_ROWS_SHOWN - 1;
        else if (key(ImGuiKey_PageUp, true)) move = -(i32)PAL_ROWS_SHOWN + 1;
        else if (key(ImGuiKey_Enter, false) || key(ImGuiKey_KeypadEnter, false)) pick = s_ui.sel;
    }
    if (s_env_run && s_ui.frames >= 3) {
        s_env_run = false;
        pick = s_ui.sel;
    }
    if (move && s_ui.hits.count) {
        i32 next = (s_ui.sel < 0 ? 0 : s_ui.sel) + move;
        if (move == 1 && s_ui.sel == (i32)s_ui.hits.count - 1) next = 0;            // arrows wrap around
        else if (move == -1 && s_ui.sel == 0) next = (i32)s_ui.hits.count - 1;
        if (next < 0) next = 0;
        if (next >= (i32)s_ui.hits.count) next = (i32)s_ui.hits.count - 1;
        s_ui.sel = next;
        s_ui.scroll_sel = true;
    }

    // Search box.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 bar_h = px(ImGui::GetFrameHeight() + fs * 0.35f);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const f32 avail = ImGui::GetContentRegionAvail().x;
    dl->AddRectFilled(p0, ImVec2(p0.x + avail, p0.y + bar_h), col32(theme_is_dark() ? g_pal.container : g_pal.surface), px(fs * 0.35f));
    dl->AddRect(p0, ImVec2(p0.x + avail, p0.y + bar_h), col32(theme_mix(g_pal.outline_variant, g_pal.primary, 0.75f)), px(fs * 0.35f), 1.5f);
    const f32 pad = px(fs * 0.6f);
    ui_icon(dl, ImVec2(p0.x + pad + fs * 0.5f, p0.y + bar_h * 0.5f), ICON_SEARCH, px(fs * 0.95f), col32(g_pal.primary));
    const f32 in_x = p0.x + pad + fs * 1.6f;
    ImGui::SetCursorScreenPos(ImVec2(in_x, p0.y + px((bar_h - ImGui::GetFrameHeight()) * 0.5f)));
    ImGui::SetNextItemWidth(p0.x + avail - pad - in_x);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, ImGui::GetStyle().FramePadding.y));
    if (s_ui.focus_in) {
        ImGui::SetKeyboardFocusHere();
        s_ui.focus_in = false;
    }
    if (ImGui::InputTextWithHint("##palette_q", "Search commands, settings, chats, projects, accounts\xE2\x80\xA6", s_ui.query, sizeof(s_ui.query)))
        refilter();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(3);
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + bar_h + px(fs * 0.35f)));

    // Results.
    if (s_ui.keys_em < 0.0f) {
        s_ui.keys_em = 0.0f;
        for (u32 i = 0; i < s_ui.sink.items.count; ++i)
            if (s_ui.sink.items.data[i].shortcut[0])
                s_ui.keys_em = fmaxf(s_ui.keys_em, text_width(g_fonts.regular, fs, s_ui.sink.items.data[i].shortcut, nullptr) / fs);
    }
    const f32 row_h = px(fs * 1.85f);
    if (!s_ui.hits.count) {
        ImGui::Dummy(ImVec2(0.0f, px(fs * 0.2f)));
        ImGui::Indent(pad);
        ImGui::TextDisabled("Nothing matches.");
        ImGui::Unindent(pad);
    } else {
        const u32 rows = s_ui.hits.count < PAL_ROWS_SHOWN ? s_ui.hits.count : PAL_ROWS_SHOWN;
        const f32 list_h = row_h * (f32)rows;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
        if (ImGui::BeginChild("##palette_list", ImVec2(0.0f, list_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoNavInputs)) {
            if (s_ui.scroll_sel && s_ui.sel >= 0) {
                const f32 y = row_h * (f32)s_ui.sel, top = ImGui::GetScrollY();
                if (y < top) ImGui::SetScrollY(y);
                else if (y + row_h > top + list_h) ImGui::SetScrollY(y + row_h - list_h);
                s_ui.scroll_sel = false;
            }
            ImGuiListClipper clip;
            clip.Begin((int)s_ui.hits.count, row_h);
            while (clip.Step())
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
                    if (draw_row((u32)i, row_h)) pick = i;
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }
    s_ui.last_mouse = io.MousePos;

    // Footer: keys, count.
    ImGui::Dummy(ImVec2(0.0f, px(fs * 0.1f)));
    ImGui::Indent(pad);
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.outline);
    ImGui::TextUnformatted("\xE2\x86\x91\xE2\x86\x93 select   Enter run   Esc close");
    char count[32];
    snprintf(count, sizeof(count), s_ui.hits.count == 1 ? "%u result" : "%u results", s_ui.hits.count);
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(count).x - pad);
    ImGui::TextUnformatted(count);
    ImGui::PopStyleColor();
    ImGui::Unindent(pad);
    ImGui::End();

    if (pick >= 0 && pick < (i32)s_ui.hits.count) {
        const PaletteItem it = s_ui.sink.items.data[s_ui.hits.data[pick].item];
        if (it.disabled) return;
        palette_close();
        mru_push(&it);
        if (it.run) it.run(&it);
    } else if (close) {
        palette_close();
    }
}
