// Config <-> ini text (config.h). Pure: no Win32.
#include "config/config.h"
#include "ce/editor_files.h"
#include "zc/ini.h"
#include "zc/str.h"
#include "llm/models.h"
#include <string.h>

static const char* const SLOT_KEYS[MSLOT_COUNT] = { "Anthropic", "OpenAI", "Google", "ClaudeCode", "Codex", "Antigravity" };
static const char* const SLOT_NAMES[MSLOT_COUNT] = { "Anthropic", "OpenAI", "Google", "Claude Code", "Codex", "Antigravity" };

const char* config_slot_key(u8 slot) { return slot < MSLOT_COUNT ? SLOT_KEYS[slot] : ""; }
const char* config_slot_name(u8 slot) { return slot < MSLOT_COUNT ? SLOT_NAMES[slot] : ""; }

void config_slot_builtin(u8 slot, ModelDefault* out) {
    *out = {};
    out->effort = EFF_HIGH;
    switch (slot) {
        case MSLOT_ANTHROPIC: str_copy(out->model, sizeof(out->model), "claude-opus-5-5"); break;
        case MSLOT_GOOGLE: str_copy(out->model, sizeof(out->model), "gemini-4-neon"); break;
        case MSLOT_CLAUDE_CODE: str_copy(out->model, sizeof(out->model), "opus"); break;
        case MSLOT_OPENAI: {
            const ModelCaps* first[1];
            if (model_list(PROV_OPENAI, first, 1)) str_copy(out->model, sizeof(out->model), first[0]->id);
            out->effort = EFF_MEDIUM;
            break;
        }
        case MSLOT_CODEX: out->effort = EFF_MEDIUM; break;
        default: break;
    }
}

void config_defaults(Config* c) {
    memset(c, 0, sizeof(*c));
    str_copy(c->theme, sizeof(c->theme), "dark");
    for (u8 i = 0; i < MSLOT_COUNT; ++i) config_slot_builtin(i, &c->model_defaults[i]);
    str_copy(c->default_mode, sizeof(c->default_mode), "ask");
    c->read_agents_md = c->read_claude_md = c->read_gemini_md = true;
    c->worktrees = true;
    c->ai_titles = true;
    c->watch_pr_ci = true;
    c->check_updates = true;
    c->editor_vim = false;
    c->editor_md_mode = ED_MD_SPLIT;
    c->editor_word_wrap = true;
    c->search_archived = true;
    c->font_size = CONFIG_FONT_SIZE_DEFAULT;
    c->ui_zoom = CONFIG_UI_ZOOM_DEFAULT;
    // Default rules: ade's help and query tools are MCP_TOOL_READONLY (run freely in every mode); browser acts only
    // inside the app's own browser (per-project profile), so it runs without prompts; act (chats, projects, settings,
    // browser_eval) follows the mode (asks in ask / auto-edit).
    static const char* const DEFAULT_RULES[] = {
        "allow mcp__ade__browser",
    };
    for (const char* r : DEFAULT_RULES) str_copy(c->rules[c->rule_count++], CONFIG_RULE_LEN, r);
}

// Appends `line` to a '\n'-separated list buffer; whole lines only (dropped when they don't fit).
static void list_add(char* buf, u32 cap, const char* line) {
    if (!line[0]) return;
    const u32 len = (u32)strlen(buf), n = (u32)strlen(line);
    if (strchr(line, '\n') || len + n + (len ? 1 : 0) + 1 > cap) return;
    if (len) buf[len] = '\n';
    memcpy(buf + len + (len ? 1 : 0), line, n + 1);
}

// Writes each line of a '\n'-separated list as `key=line`.
static void list_put(Vec<char>* out, const char* key, const char* list) {
    for (const char* p = list; *p;) {
        const char* e = strchr(p, '\n');
        const u32 n = e ? (u32)(e - p) : (u32)strlen(p);
        if (n) ini_put_n(out, key, p, n);
        p += n + (e ? 1 : 0);
    }
}

static void parse_general(Config* c, const IniDoc* d) {
    const u32 s = ini_section(d, "General");
    if (s == INI_NONE) return;
    ini_get_str(d, s, "Theme", c->theme, sizeof(c->theme));
    c->default_account = (u32)ini_get_i64(d, s, "DefaultAccount", c->default_account, 0, 0xFFFFFFFFll);
    ini_get_str(d, s, "DefaultMode", c->default_mode, sizeof(c->default_mode));
    ini_get_str(d, s, "Shell", c->shell, sizeof(c->shell));
    c->read_agents_md = ini_get_bool(d, s, "AgentsMd", c->read_agents_md);
    c->read_claude_md = ini_get_bool(d, s, "ClaudeMd", c->read_claude_md);
    c->read_gemini_md = ini_get_bool(d, s, "GeminiMd", c->read_gemini_md);
    c->worktrees = ini_get_bool(d, s, "Worktrees", c->worktrees);
    c->ai_titles = ini_get_bool(d, s, "AiTitles", c->ai_titles);
    c->watch_pr_ci = ini_get_bool(d, s, "WatchPrCi", c->watch_pr_ci);
    c->close_to_tray = ini_get_bool(d, s, "CloseToTray", c->close_to_tray);
    c->peregrine = ini_get_bool(d, s, "Peregrine", c->peregrine);
    c->check_updates = ini_get_bool(d, s, "CheckUpdates", c->check_updates);
    ini_get_str(d, s, "SkipUpdateTag", c->skip_update_tag, sizeof(c->skip_update_tag));
    c->editor_vim = ini_get_bool(d, s, "EditorVim", c->editor_vim);
    if (ini_has(d, s, "EditorMdMode")) {
        const char* v = ini_get(d, s, "EditorMdMode");
        if (str_ieq(v, "raw")) c->editor_md_mode = ED_MD_RAW;
        else if (str_ieq(v, "preview")) c->editor_md_mode = ED_MD_PREVIEW;
        else if (str_ieq(v, "split")) c->editor_md_mode = ED_MD_SPLIT;
    }
    c->editor_word_wrap = ini_get_bool(d, s, "EditorWordWrap", c->editor_word_wrap);
    c->search_archived = ini_get_bool(d, s, "SearchArchived", c->search_archived);
    c->font_size = ini_get_f32(d, s, "FontSize", c->font_size, 6.0f, 72.0f);
    c->ui_zoom = ini_get_f32(d, s, "UiZoom", c->ui_zoom, CONFIG_UI_ZOOM_MIN, CONFIG_UI_ZOOM_MAX);
}

// Old files: one global [General] DefaultModel / DefaultEffort. The model goes to its provider's slot (with the
// effort); an effort alone applies to the API providers' slots.
static void migrate_global_default(Config* c, const IniDoc* d) {
    const u32 s = ini_section(d, "General");
    if (s == INI_NONE) return;
    char model[96] = "";
    ini_get_str(d, s, "DefaultModel", model, sizeof(model));
    const u8 effort = ini_has(d, s, "DefaultEffort") ? effort_from_id(ini_get(d, s, "DefaultEffort")) : (u8)EFF_DEFAULT;
    static const u8 NATIVE[][2] = { { PROV_ANTHROPIC, MSLOT_ANTHROPIC }, { PROV_OPENAI, MSLOT_OPENAI }, { PROV_GOOGLE, MSLOT_GOOGLE } };
    for (const auto& n : NATIVE) {
        ModelDefault* md = &c->model_defaults[n[1]];
        if (model[0] && model_find(n[0], model)) {
            str_copy(md->model, sizeof(md->model), model);
            if (effort < EFF_COUNT) md->effort = effort;
        } else if (!model[0] && effort < EFF_COUNT) {
            md->effort = effort;
        }
    }
}

// "<model>:<effort>" (the effort after the last ':' when it names one; else the whole value is the model).
static void parse_slot(ModelDefault* md, const char* v) {
    const char* colon = strrchr(v, ':');
    const u8 e = colon ? effort_from_id(colon + 1) : (u8)EFF_DEFAULT;
    if (colon && (e < EFF_COUNT || !strcmp(colon + 1, "default"))) {     // "default": keep the built-in effort
        const u32 n = (u32)(colon - v);
        if (n < sizeof(md->model)) {
            memcpy(md->model, v, n);
            md->model[n] = 0;
        }
        if (e < EFF_COUNT) md->effort = e;
    } else if (strlen(v) < sizeof(md->model)) {
        str_copy(md->model, sizeof(md->model), v);
    }
}

static void parse_defaults(Config* c, const IniDoc* d) {
    const u32 s = ini_section(d, "Defaults");
    if (s == INI_NONE) {
        migrate_global_default(c, d);
        return;
    }
    for (u8 i = 0; i < MSLOT_COUNT; ++i)
        if (ini_has(d, s, SLOT_KEYS[i])) parse_slot(&c->model_defaults[i], ini_get(d, s, SLOT_KEYS[i]));
}

static void parse_rules(Config* c, const IniDoc* d) {
    // A saved [Permission] section replaces the default rules (the user may have removed them).
    if (ini_section(d, "Permission") != INI_NONE) c->rule_count = 0;
    for (u32 s = ini_section(d, "Permission"); s != INI_NONE; s = ini_section(d, "Permission", s))
        for (u32 e = ini_next(d, s, "Rule"); e != INI_NONE && c->rule_count < CONFIG_RULE_MAX; e = ini_next(d, s, "Rule", e))
            if (ini_value(d, e)[0]) str_copy(c->rules[c->rule_count++], CONFIG_RULE_LEN, ini_value(d, e));
}

static void parse_mcp(Config* c, const IniDoc* d) {
    for (u32 s = ini_section(d, "McpServer"); s != INI_NONE && c->mcp_count < CONFIG_MCP_MAX; s = ini_section(d, "McpServer", s)) {
        McpServerConf m = {};
        m.enabled = true;
        ini_get_str(d, s, "Name", m.name, sizeof(m.name));
        ini_get_str(d, s, "Command", m.command, sizeof(m.command));
        ini_get_str(d, s, "Url", m.url, sizeof(m.url));
        m.enabled = ini_get_bool(d, s, "Enabled", true);
        for (u32 e = ini_next(d, s, "Arg"); e != INI_NONE; e = ini_next(d, s, "Arg", e)) list_add(m.args, sizeof(m.args), ini_value(d, e));
        for (u32 e = ini_next(d, s, "Env"); e != INI_NONE; e = ini_next(d, s, "Env", e))
            if (strchr(ini_value(d, e), '=')) list_add(m.env, sizeof(m.env), ini_value(d, e));
        if (m.name[0] && (m.command[0] || m.url[0])) c->mcp[c->mcp_count++] = m;
    }
}

static void parse_placement(const IniDoc* d, const char* section, bool* has, i32* x, i32* y, i32* w, i32* h, bool* max) {
    const u32 s = ini_section(d, section);
    if (s == INI_NONE || !ini_has(d, s, "W") || !ini_has(d, s, "H")) return;
    const i64 lim = 1000000;
    const i64 vw = ini_get_i64(d, s, "W", 0, 0, lim), vh = ini_get_i64(d, s, "H", 0, 0, lim);
    if (vw <= 0 || vh <= 0) return;
    *has = true;
    *x = (i32)ini_get_i64(d, s, "X", 0, -lim, lim);
    *y = (i32)ini_get_i64(d, s, "Y", 0, -lim, lim);
    *w = (i32)vw;
    *h = (i32)vh;
    *max = ini_get_bool(d, s, "Maximized", false);
}

static const char* editor_md_mode_str(u8 m) {
    switch (m) {
        case ED_MD_RAW: return "raw";
        case ED_MD_PREVIEW: return "preview";
        default: return "split";
    }
}

void config_parse(Config* c, const char* text, u64 len) {
    IniDoc d = {};
    if (ini_parse(&d, text, len)) {
        parse_general(c, &d);
        parse_defaults(c, &d);
        parse_rules(c, &d);
        parse_mcp(c, &d);
        parse_placement(&d, "Window", &c->has_placement, &c->win_x, &c->win_y, &c->win_w, &c->win_h, &c->maximized);
        parse_placement(&d, "EditorWindow", &c->ed_has_placement, &c->ed_x, &c->ed_y, &c->ed_w, &c->ed_h, &c->ed_maximized);
    }
    ini_free(&d);
}

void config_write(const Config* c, Vec<char>* out) {
    ini_put_section(out, "General");
    ini_put(out, "Theme", c->theme);
    ini_put_u64(out, "DefaultAccount", c->default_account);
    ini_put(out, "DefaultMode", c->default_mode);
    ini_put(out, "Shell", c->shell);
    ini_put_bool(out, "AgentsMd", c->read_agents_md);
    ini_put_bool(out, "ClaudeMd", c->read_claude_md);
    ini_put_bool(out, "GeminiMd", c->read_gemini_md);
    ini_put_bool(out, "Worktrees", c->worktrees);
    ini_put_bool(out, "AiTitles", c->ai_titles);
    ini_put_bool(out, "WatchPrCi", c->watch_pr_ci);
    ini_put_bool(out, "CloseToTray", c->close_to_tray);
    ini_put_bool(out, "Peregrine", c->peregrine);
    ini_put_bool(out, "CheckUpdates", c->check_updates);
    if (c->skip_update_tag[0]) ini_put(out, "SkipUpdateTag", c->skip_update_tag);
    ini_put_bool(out, "EditorVim", c->editor_vim);
    ini_put(out, "EditorMdMode", editor_md_mode_str(c->editor_md_mode));
    ini_put_bool(out, "EditorWordWrap", c->editor_word_wrap);
    ini_put_bool(out, "SearchArchived", c->search_archived);
    ini_put_f32(out, "FontSize", c->font_size);
    ini_put_f32(out, "UiZoom", c->ui_zoom);
    ini_put_section(out, "Defaults");
    for (u8 i = 0; i < MSLOT_COUNT; ++i) {
        const ModelDefault* md = &c->model_defaults[i];
        char v[128];
        str_copy(v, sizeof(v), md->model);
        str_append(v, sizeof(v), ":");
        str_append(v, sizeof(v), effort_id(md->effort < EFF_COUNT ? md->effort : (u8)EFF_HIGH));
        ini_put(out, SLOT_KEYS[i], v);
    }
    ini_put_section(out, "Permission");
    for (u32 i = 0; i < c->rule_count && i < CONFIG_RULE_MAX; ++i) ini_put(out, "Rule", c->rules[i]);
    for (u32 i = 0; i < c->mcp_count && i < CONFIG_MCP_MAX; ++i) {
        const McpServerConf* m = &c->mcp[i];
        ini_put_section(out, "McpServer");
        ini_put(out, "Name", m->name);
        if (m->command[0]) ini_put(out, "Command", m->command);
        list_put(out, "Arg", m->args);
        list_put(out, "Env", m->env);
        if (m->url[0]) ini_put(out, "Url", m->url);
        ini_put_bool(out, "Enabled", m->enabled);
    }
    if (c->has_placement) {
        ini_put_section(out, "Window");
        ini_put_i64(out, "X", c->win_x);
        ini_put_i64(out, "Y", c->win_y);
        ini_put_i64(out, "W", c->win_w);
        ini_put_i64(out, "H", c->win_h);
        ini_put_bool(out, "Maximized", c->maximized);
    }
    if (c->ed_has_placement) {
        ini_put_section(out, "EditorWindow");
        ini_put_i64(out, "X", c->ed_x);
        ini_put_i64(out, "Y", c->ed_y);
        ini_put_i64(out, "W", c->ed_w);
        ini_put_i64(out, "H", c->ed_h);
        ini_put_bool(out, "Maximized", c->ed_maximized);
    }
}
