// App config (config/config.h) and paths (project/paths.h). File helpers are tested in libzcomms.
#include "config/config.h"
#include "ce/editor_files.h"
#include "zc/fileio.h"
#include "zc/json.h"
#include "zc/str.h"
#include "llm/ids.h"
#include "project/paths.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

// Every test that touches files points paths at its own scratch folder first.
static void use_scratch(const char* name, char* dir, u32 cap) {
    test_temp_path8(name, dir, cap);
    paths_init(dir, nullptr, false);
}

TEST(test_config_defaults, "config: defaults and pure parse / write round trip") {
    static Config c, back;
    config_defaults(&c);
    CHECK(!strcmp(c.theme, "dark") && !strcmp(c.default_mode, "ask"));
    const ModelDefault* md = c.model_defaults;
    CHECK(!strcmp(md[MSLOT_ANTHROPIC].model, "claude-opus-5-5") && md[MSLOT_ANTHROPIC].effort == EFF_HIGH);
    CHECK(!strcmp(md[MSLOT_GOOGLE].model, "gemini-4-neon") && md[MSLOT_GOOGLE].effort == EFF_HIGH);
    CHECK(!strcmp(md[MSLOT_CLAUDE_CODE].model, "opus") && md[MSLOT_CLAUDE_CODE].effort == EFF_HIGH);
    CHECK(!strncmp(md[MSLOT_OPENAI].model, "gpt-", 4) && md[MSLOT_OPENAI].effort == EFF_MEDIUM);
    CHECK(!md[MSLOT_CODEX].model[0] && md[MSLOT_CODEX].effort == EFF_MEDIUM && !md[MSLOT_AGY].model[0] && md[MSLOT_AGY].effort == EFF_HIGH);
    CHECK(c.read_agents_md && c.read_claude_md && c.read_gemini_md && c.worktrees && c.ai_titles && !c.close_to_tray && !c.peregrine && c.check_updates && c.search_archived && !c.skip_update_tag[0] && c.font_size == CONFIG_FONT_SIZE_DEFAULT && c.ui_zoom == CONFIG_UI_ZOOM_DEFAULT);
    CHECK(c.rule_count == 1 && !strcmp(c.rules[0], "allow mcp__ade__browser"));
    CHECK(c.mcp_count == 0 && !c.has_placement);
    {   // a saved [Permission] section replaces the defaults (no duplicates across loads; removals stick)
        static Config r;
        config_defaults(&r);
        const char* ini = "[Permission]\r\nRule=allow shell npm test\r\n";
        config_parse(&r, ini, strlen(ini));
        CHECK(r.rule_count == 1 && !strcmp(r.rules[0], "allow shell npm test"));
        config_defaults(&r);
        const char* empty = "[Permission]\r\n";
        config_parse(&r, empty, strlen(empty));
        CHECK(r.rule_count == 0);
    }

    str_copy(c.theme, sizeof(c.theme), "light");
    c.default_account = 42;
    str_copy(c.model_defaults[MSLOT_ANTHROPIC].model, sizeof(c.model_defaults[0].model), "claude-sonnet-5-5");
    c.model_defaults[MSLOT_ANTHROPIC].effort = EFF_XHIGH;
    str_copy(c.model_defaults[MSLOT_CODEX].model, sizeof(c.model_defaults[0].model), "gpt-6.2-sol:fast");  // ':' in the id
    c.model_defaults[MSLOT_CODEX].effort = EFF_LOW;
    str_copy(c.default_mode, sizeof(c.default_mode), "auto-edit");
    str_copy(c.shell, sizeof(c.shell), "C:\\Program Files\\Git\\bin\\bash.exe");
    c.read_claude_md = false;
    c.font_size = 13.5f;
    c.ui_zoom = 1.5f;
    c.rule_count = 3;
    str_copy(c.rules[0], CONFIG_RULE_LEN, "allow shell: git status*");
    str_copy(c.rules[1], CONFIG_RULE_LEN, "deny write: secrets/** ; with a semicolon");
    str_copy(c.rules[2], CONFIG_RULE_LEN, "  ask  read: \"quoted\"  ");
    c.mcp_count = 2;
    McpServerConf* m = &c.mcp[0];
    str_copy(m->name, sizeof(m->name), "files");
    str_copy(m->command, sizeof(m->command), "npx");
    str_copy(m->args, sizeof(m->args), "-y\n@scope/server\n--root=C:\\x y");
    str_copy(m->env, sizeof(m->env), "A=1\nPATH=C:\\bin;%PATH%");
    m->enabled = false;
    str_copy(c.mcp[1].name, sizeof(c.mcp[1].name), "remote");
    str_copy(c.mcp[1].url, sizeof(c.mcp[1].url), "https://example.invalid/mcp");
    c.mcp[1].enabled = true;
    c.worktrees = false;
    c.ai_titles = false;
    c.close_to_tray = true;
    c.peregrine = true;
    c.check_updates = false;
    c.search_archived = false;
    str_copy(c.skip_update_tag, sizeof(c.skip_update_tag), "v0.6.0");
    c.has_placement = true;
    c.win_x = -1920;
    c.win_y = 10;
    c.win_w = 1600;
    c.win_h = 900;
    c.maximized = true;

    Vec<char> text = {};
    config_write(&c, &text);
    config_defaults(&back);
    config_parse(&back, text.data, text.count);
    CHECK(!strcmp(back.theme, "light") && back.default_account == 42 && !strcmp(back.default_mode, "auto-edit"));
    CHECK(!strcmp(back.model_defaults[MSLOT_ANTHROPIC].model, "claude-sonnet-5-5") && back.model_defaults[MSLOT_ANTHROPIC].effort == EFF_XHIGH);
    CHECK(!strcmp(back.model_defaults[MSLOT_CODEX].model, "gpt-6.2-sol:fast") && back.model_defaults[MSLOT_CODEX].effort == EFF_LOW);
    CHECK(!strcmp(back.model_defaults[MSLOT_GOOGLE].model, "gemini-4-neon") && back.model_defaults[MSLOT_GOOGLE].effort == EFF_HIGH);
    CHECK(!strcmp(back.shell, c.shell));
    CHECK(back.read_agents_md && !back.read_claude_md && back.read_gemini_md && !back.worktrees && !back.ai_titles && back.close_to_tray && back.peregrine && !back.check_updates && !back.search_archived && !strcmp(back.skip_update_tag, "v0.6.0") && back.font_size == 13.5f && back.ui_zoom == 1.5f);
    CHECK(back.rule_count == 3);
    for (u32 i = 0; i < 3; ++i) CHECKF(!strcmp(back.rules[i], c.rules[i]), "rule %u: [%s]", i, back.rules[i]);
    CHECK(back.mcp_count == 2);
    CHECK(!strcmp(back.mcp[0].name, "files") && !strcmp(back.mcp[0].command, "npx") && !back.mcp[0].enabled);
    CHECK(!strcmp(back.mcp[0].args, m->args) && !strcmp(back.mcp[0].env, m->env));
    CHECK(!strcmp(back.mcp[1].url, c.mcp[1].url) && back.mcp[1].enabled && !back.mcp[1].command[0]);
    CHECK(back.has_placement && back.win_x == -1920 && back.win_y == 10 && back.win_w == 1600 && back.win_h == 900 && back.maximized);
    vec_free(&text);
}

TEST(test_config_model_defaults, "config: [Defaults] per provider; old global DefaultModel / DefaultEffort migrate") {
    static Config c;
    config_defaults(&c);
    const char* old = "[General]\r\nDefaultModel=gemini-4-carbon\r\nDefaultEffort=low\r\n";
    config_parse(&c, old, strlen(old));
    CHECK(!strcmp(c.model_defaults[MSLOT_GOOGLE].model, "gemini-4-carbon") && c.model_defaults[MSLOT_GOOGLE].effort == EFF_LOW);
    CHECK(!strcmp(c.model_defaults[MSLOT_ANTHROPIC].model, "claude-opus-5-5") && c.model_defaults[MSLOT_ANTHROPIC].effort == EFF_HIGH);
    config_defaults(&c);
    const char* effort_only = "[General]\r\nDefaultModel=\r\nDefaultEffort=xhigh\r\n";
    config_parse(&c, effort_only, strlen(effort_only));
    CHECK(c.model_defaults[MSLOT_ANTHROPIC].effort == EFF_XHIGH && c.model_defaults[MSLOT_OPENAI].effort == EFF_XHIGH);
    CHECK(c.model_defaults[MSLOT_CLAUDE_CODE].effort == EFF_HIGH);      // harness slots untouched
    // A [Defaults] section wins; the old keys are ignored then. A suffix that names no effort is part of the model.
    config_defaults(&c);
    const char* both = "[General]\r\nDefaultModel=gemini-4-carbon\r\n[Defaults]\r\nClaudeCode=sonnet:max\r\nGoogle=gemini-3.8-flash\r\n"
                       "Codex=:low\r\nAntigravity=x:default\r\nOpenAI=:ludicrous\r\n";
    config_parse(&c, both, strlen(both));
    CHECK(!strcmp(c.model_defaults[MSLOT_CLAUDE_CODE].model, "sonnet") && c.model_defaults[MSLOT_CLAUDE_CODE].effort == EFF_MAX);
    CHECK(!strcmp(c.model_defaults[MSLOT_GOOGLE].model, "gemini-3.8-flash") && c.model_defaults[MSLOT_GOOGLE].effort == EFF_HIGH);
    CHECK(!c.model_defaults[MSLOT_CODEX].model[0] && c.model_defaults[MSLOT_CODEX].effort == EFF_LOW);
    CHECK(!strcmp(c.model_defaults[MSLOT_AGY].model, "x") && c.model_defaults[MSLOT_AGY].effort == EFF_HIGH);
    CHECK(!strcmp(c.model_defaults[MSLOT_OPENAI].model, ":ludicrous") && c.model_defaults[MSLOT_OPENAI].effort == EFF_MEDIUM);
    // Written back as model:effort.
    Vec<char> text = {};
    config_write(&c, &text);
    vec_push(&text, '\0');
    CHECK(text.data && strstr(text.data, "[Defaults]") && strstr(text.data, "ClaudeCode=sonnet:max") && strstr(text.data, "Codex=:low"));
    CHECK(!strstr(text.data, "DefaultModel") && !strstr(text.data, "DefaultEffort"));
    vec_free(&text);
}

TEST(test_config_bad_values, "config: bad values keep defaults, bounds hold") {
    static Config c;
    config_defaults(&c);
    const char* text = "[General]\nFontSize=1000\nUiZoom=9\nDefaultEffort=ludicrous\nAgentsMd=perhaps\nDefaultAccount=-5\n"
                       "UnknownKey=1\n[Window]\nX=1\nY=2\nW=0\nH=100\n[McpServer]\nName=no-command\n"
                       "[McpServer]\nCommand=nameless\n[Unknown]\nx=y\n";
    config_parse(&c, text, strlen(text));
    CHECK(c.font_size == 72.0f);                    // clamped
    CHECK(c.ui_zoom == CONFIG_UI_ZOOM_MAX);
    CHECK(c.model_defaults[MSLOT_ANTHROPIC].effort == EFF_HIGH && c.model_defaults[MSLOT_OPENAI].effort == EFF_MEDIUM);
    CHECK(c.read_agents_md);
    CHECK(c.default_account == 0);
    CHECK(!c.has_placement);
    CHECK(c.mcp_count == 0);
    // Too many rules: the table stops at its size.
    Vec<char> many = {};
    buf_printf(&many, "[Permission]\n");
    for (u32 i = 0; i < CONFIG_RULE_MAX + 50; ++i) buf_printf(&many, "Rule=allow tool%u\n", i);
    config_parse(&c, many.data, many.count);
    CHECK(c.rule_count == CONFIG_RULE_MAX);
    vec_free(&many);
}

TEST(test_config_files, "config: load / save / instructions / --ini none") {
    char dir[PATH_CAP];
    use_scratch("config", dir, sizeof(dir));
    CHECK(!strcmp(paths_config_dir(), dir) && !strcmp(paths_data_dir(), dir));
    CHECK(str_starts_with(paths_ini_file(), dir) && strstr(paths_ini_file(), "multi-acc-ade.ini"));
    CHECK(str_starts_with(paths_cred_prefix(), "multi-acc-ade-scratch/"));

    static Config c;
    CHECK(!config_load(&c));                        // missing: defaults
    CHECK(!strcmp(c.theme, "dark"));
    str_copy(c.theme, sizeof(c.theme), "contrast");
    CHECK(config_save(&c));
    CHECK(config_save(&c));                         // replacing an existing file
    static Config back;
    CHECK(config_load(&back) && !strcmp(back.theme, "contrast"));

    u32 len = 99;
    char* ins = config_instructions_load(&len);
    CHECK(ins && len == 0 && !ins[0]);
    free(ins);
    const char* text = "# Mine\r\nLine two\n\n\xE2\x9C\x93 done\n";
    CHECK(config_instructions_save(text, (u32)strlen(text)));
    ins = config_instructions_load(&len);
    CHECK(ins && len == strlen(text) && !strcmp(ins, text));
    free(ins);

    // --ini none: defaults, nothing read or written.
    paths_init(dir, "none-ignored", true);
    CHECK(paths_ini_none() && !paths_ini_file()[0]);
    CHECK(!config_load(&back) && !strcmp(back.theme, "dark"));
    CHECK(!config_save(&c));
    ins = config_instructions_load(&len);
    CHECK(ins && len == 0);
    free(ins);
    CHECK(!config_instructions_save("x", 1));

    // --ini <file>: instructions.md moves beside it.
    char ini[PATH_CAP], sub[PATH_CAP];
    path_join(sub, sizeof(sub), dir, "other");
    path_join(ini, sizeof(ini), sub, "custom.ini");
    paths_init(dir, ini, false);
    CHECK(!strcmp(paths_ini_file(), ini));
    CHECK(config_save(&c) && path_is_file(ini));
    CHECK(config_instructions_save("y", 1));
    char md[PATH_CAP];
    path_join(md, sizeof(md), sub, "instructions.md");
    CHECK(path_is_file(md));
}

TEST(test_paths_dirs, "config: paths folders and ids") {
    char dir[PATH_CAP], out[PATH_CAP];
    use_scratch("paths", dir, sizeof(dir));
    CHECK(paths_sessions_dir("0123456789abcdef", out, sizeof(out)) && path_is_dir(out) && strstr(out, "\\sessions\\0123456789abcdef"));
    CHECK(paths_checkpoints_dir("20261204-120000-abcdef", out, sizeof(out)) && path_is_dir(out));
    CHECK(paths_harness_dir(7, out, sizeof(out)) && path_is_dir(out) && strstr(out, "\\harness\\7"));
    CHECK(paths_tools_dir(out, sizeof(out)) && path_is_dir(out));
    CHECK(!paths_sessions_dir("..\\evil", out, sizeof(out)) && !out[0]);
    CHECK(!paths_sessions_dir("", out, sizeof(out)));
    CHECK(!paths_harness_dir(0, out, sizeof(out)));
    CHECK(path_id_ok("abc-DEF_1.2") && !path_id_ok(".hidden") && !path_id_ok("a/b") && !path_id_ok("a\\b") && !path_id_ok("a:b"));
    char long_id[80];
    memset(long_id, 'a', 70);
    long_id[70] = 0;
    CHECK(!path_id_ok(long_id));
    // Two scratch dirs → two credential prefixes.
    char p1[64];
    str_copy(p1, sizeof(p1), paths_cred_prefix());
    use_scratch("paths2", dir, sizeof(dir));
    CHECK(strcmp(p1, paths_cred_prefix()) != 0);
    CHECK(hash_fnv1a64("", 0) == 0xCBF29CE484222325ull && hash_fnv1a64("a", 1) == 0xAF63DC4C8601EC8Cull);
}

TEST(test_config_editor, "config: editor settings and [EditorWindow] round trip") {
    static Config c, back;
    config_defaults(&c);
    CHECK(!c.editor_vim && c.editor_md_mode == ED_MD_SPLIT && c.editor_word_wrap && !c.ed_has_placement);

    // Roundtrip all three markdown modes + editor flags + [EditorWindow].
    const u8 modes[] = { ED_MD_RAW, ED_MD_PREVIEW, ED_MD_SPLIT };
    for (u8 m : modes) {
        config_defaults(&c);
        c.editor_vim = true;
        c.editor_md_mode = m;
        c.editor_word_wrap = false;
        c.ed_has_placement = true;
        c.ed_x = -800;
        c.ed_y = 120;
        c.ed_w = 1100;
        c.ed_h = 760;
        c.ed_maximized = (m == ED_MD_PREVIEW);

        Vec<char> text = {};
        config_write(&c, &text);
        config_defaults(&back);
        config_parse(&back, text.data, text.count);
        CHECK(back.editor_vim == true);
        CHECK(back.editor_md_mode == m);
        CHECK(back.editor_word_wrap == false);
        CHECK(back.ed_has_placement && back.ed_x == -800 && back.ed_y == 120 && back.ed_w == 1100 && back.ed_h == 760);
        CHECK(back.ed_maximized == (m == ED_MD_PREVIEW));
        vec_free(&text);
    }

    // Invalid EditorMdMode and invalid [EditorWindow] dimensions keep defaults.
    config_defaults(&c);
    const char* bad = "[General]\r\nEditorMdMode=bogus\r\nEditorVim=maybe\r\nEditorWordWrap=nope\r\n"
                      "[EditorWindow]\r\nX=10\r\nY=20\r\nW=0\r\nH=400\r\n";
    config_parse(&c, bad, strlen(bad));
    CHECK(!c.editor_vim && c.editor_md_mode == ED_MD_SPLIT && c.editor_word_wrap && !c.ed_has_placement);
}
