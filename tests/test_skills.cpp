// Skills: frontmatter parsing, discovery precedence (temp folders), index text, the skill tool.
#include "agent/fsutil.h"
#include "agent/tool.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/skills.h"
#include "test.h"
#include <stdio.h>
#include <string.h>

static bool fm(const char* text, SkillMeta* m) { return skill_parse_frontmatter(text, (u32)strlen(text), m); }

TEST(test_skill_frontmatter, "skills: frontmatter parsing") {
    SkillMeta m;
    const char* doc = "---\nname: pdf-tools\ndescription: Work with PDFs. Use when: reading forms\n---\n# Body\n";
    CHECK(fm(doc, &m));
    CHECK(!strcmp(m.name, "pdf-tools") && !strcmp(m.description, "Work with PDFs. Use when: reading forms"));
    CHECK(!strcmp(&doc[m.body_offset], "# Body\n"));

    // BOM, CRLF, quotes with escapes, comments, unknown keys, nested maps.
    CHECK(fm("\xEF\xBB\xBF---\r\nname: \"q-name\"   \r\n# comment\r\nmetadata:\r\n  name: nested\r\n  x: 1\r\n"
             "description: 'It''s \"quoted\"' # not a comment inside\r\nlicense: MIT\r\n---\r\nbody",
             &m));
    CHECK(!strcmp(m.name, "q-name"));
    CHECK(!strcmp(m.description, "It's \"quoted\""));
    CHECK(fm("---\nname: a\ndescription: \"tab\\there \\u00e9 \\\"x\\\"\"\n---\n", &m) && !strcmp(m.description, "tab\there \xC3\xA9 \"x\""));
    CHECK(fm("---\nname: a\ndescription: plain # trailing comment\n---\n", &m) && !strcmp(m.description, "plain"));

    // Block scalars: literal keeps newlines, folded joins lines; chomping indicators accepted.
    CHECK(fm("---\nname: blk\ndescription: |\n  line one\n  line two\n\n  after blank\nother: x\n---\n", &m));
    CHECK(!strcmp(m.description, "line one\nline two\n\nafter blank"));
    CHECK(fm("---\ndescription: >-\n    folded\n    text\n\n    para\nname: f\n---\n", &m));
    CHECK(!strcmp(m.description, "folded text\npara") && !strcmp(m.name, "f"));
    // Plain multi-line scalar and a quoted value over two lines.
    CHECK(fm("---\nname: ml\ndescription: first part\n  second part\n---\n", &m) && !strcmp(m.description, "first part second part"));
    CHECK(fm("---\nname: ml\ndescription: \"one\n  two\"\n---\n", &m) && !strcmp(m.description, "one two"));
    // Missing pieces.
    CHECK(!fm("name: x\n", &m));
    CHECK(!fm("---\nname: x\ndescription: never closed\n", &m));
    CHECK(!fm("", &m));
    CHECK(fm("---\n---\n", &m) && !m.name[0] && !m.description[0]);
    // Description capped (UTF-8 safe), frontmatter over the limit rejected.
    char big[4000];
    strcpy(big, "---\nname: big\ndescription: ");
    u32 n = (u32)strlen(big);
    while (n < 3000) { memcpy(big + n, "\xC3\xA9", 2); n += 2; }
    strcpy(big + n, "\n---\n");
    CHECK(fm(big, &m) && strlen(m.description) == 1024);
    Vec<char> huge = {};
    buf_append(&huge, "---\nname: h\n", 12);
    for (u32 i = 0; i < 1000; ++i) buf_append(&huge, "pad: xxxxxxxxxx\n", 16);
    buf_append(&huge, "---\n", 4);
    CHECK(!skill_parse_frontmatter(huge.data, huge.count, &m));
    vec_free(&huge);

    CHECK(skill_name_ok("git-workflow") && skill_name_ok("a") && skill_name_ok("Mixed_Case"));
    CHECK(!skill_name_ok("") && !skill_name_ok("-x") && !skill_name_ok("x-") && !skill_name_ok("a b") && !skill_name_ok("../x"));
}

static void put_skill(const char* dir, const char* folder, const char* name, const char* desc, const char* body = "Do it.\n") {
    char path[PATH_CAP], err[256];
    snprintf(path, sizeof(path), "%s\\%s\\SKILL.md", dir, folder);
    char text[2048];
    snprintf(text, sizeof(text), "---\nname: %s\ndescription: %s\n---\n\n%s", name, desc, body);
    CHECKF(fs_write_atomic(path, text, (u32)strlen(text), err, sizeof(err)), "%s", err);
}

static void put_file(const char* path, const char* text) {
    char err[256];
    CHECKF(fs_write_atomic(path, text, (u32)strlen(text), err, sizeof(err)), "%s", err);
}

TEST(test_skill_discovery, "skills: discovery precedence and index") {
    char base[PATH_CAP], bundled[PATH_CAP], user[PATH_CAP], home[PATH_CAP], proj[PATH_CAP], extra[PATH_CAP], d[PATH_CAP];
    test_temp_path8("skills-disc", base, sizeof(base));
    snprintf(bundled, sizeof(bundled), "%s\\bundled", base);
    snprintf(user, sizeof(user), "%s\\user", base);
    snprintf(home, sizeof(home), "%s\\home", base);
    snprintf(proj, sizeof(proj), "%s\\proj", base);
    snprintf(extra, sizeof(extra), "%s\\extra", base);

    put_skill(bundled, "alpha", "alpha", "bundled alpha");
    put_skill(bundled, "beta", "beta", "bundled beta");
    put_skill(bundled, "gamma", "gamma", "bundled gamma");
    put_skill(bundled, "nodesc", "nodesc", "");
    put_skill(bundled, "badname", "bad name!", "invalid");
    put_skill(bundled, "fromfolder", "", "named after its folder");
    snprintf(d, sizeof(d), "%s\\.claude\\skills", home);
    put_skill(d, "beta", "beta", "home claude beta");
    snprintf(d, sizeof(d), "%s\\.agents\\skills", home);
    put_skill(d, "beta-agents", "BETA", "home agents beta (overridden by .claude)");
    put_skill(user, "gamma", "gamma", "user gamma");
    snprintf(d, sizeof(d), "%s\\.agents\\skills", proj);
    put_skill(d, "gamma", "gamma", "project agents gamma");
    snprintf(d, sizeof(d), "%s\\.ade\\skills", proj);
    put_skill(d, "gamma", "gamma", "project ade gamma");
    put_skill(d, "delta", "delta", "project delta\n  second line");
    snprintf(d, sizeof(d), "%s\\.claude\\skills", extra);
    put_skill(d, "delta", "delta", "extra root delta (main root wins)");
    put_skill(d, "epsilon", "epsilon", "extra epsilon");

    const SkillSources src = { bundled, user, home };
    skills_set_sources(&src);
    const char* roots[] = { proj, extra };
    SkillList list = {};
    skills_scan(roots, 2, &list);
    CHECKF(list.items.count == 6, "got %u skills", list.items.count);
    for (u32 i = 1; i < list.items.count; ++i) CHECK(_stricmp(list.items.data[i - 1].name, list.items.data[i].name) < 0);
    const Skill* s = skill_find(&list, "alpha");
    CHECK(s && s->scope == SKILL_BUNDLED && !strcmp(s->description, "bundled alpha"));
    s = skill_find(&list, "BETA");
    CHECK(s && s->scope == SKILL_USER && !strcmp(s->description, "home claude beta"));
    s = skill_find(&list, "gamma");
    CHECK(s && s->scope == SKILL_PROJECT && !strcmp(s->description, "project ade gamma"));
    s = skill_find(&list, "delta");
    CHECK(s && !strcmp(s->description, "project delta second line") && strstr(s->dir, "\\proj\\"));
    CHECK(skill_find(&list, "epsilon") && skill_find(&list, "fromfolder"));
    CHECK(!skill_find(&list, "nodesc") && !skill_find(&list, "bad name!"));

    Vec<char> idx = {};
    skills_index_text(&list, &idx);
    vec_push(&idx, '\0');
    if (g_verbose) printf("%s", idx.data);
    CHECK(!strncmp(idx.data, "- alpha: bundled alpha\n", 23));
    CHECK(strstr(idx.data, "- delta: project delta second line\n") != nullptr);
    CHECK(!strstr(idx.data, "SKILL.md"));
    CHECK(!strchr(idx.data, '\\'));
    idx.count = 0;
    skills_index_text(&list, &idx, 0, true);
    vec_push(&idx, '\0');
    CHECK(strstr(idx.data, "/SKILL.md): bundled alpha\n") != nullptr);
    CHECK(!strchr(idx.data, '\\'));
    idx.count = 0;
    skills_index_text(&list, &idx, 100);
    vec_push(&idx, '\0');
    CHECK(strstr(idx.data, "more skills not listed") != nullptr && idx.count < 200);

    // skills_scan_ade skips home / project .claude and .agents folders (which harnesses scan themselves).
    SkillList ade_list = {};
    skills_scan_ade(roots, 2, &ade_list);
    CHECK(skill_find(&ade_list, "alpha") && skill_find(&ade_list, "fromfolder"));
    CHECK(skill_find(&ade_list, "gamma") && skill_find(&ade_list, "delta"));
    const Skill* ab = skill_find(&ade_list, "beta");
    CHECK(ab && ab->scope == SKILL_BUNDLED && !strcmp(ab->description, "bundled beta"));
    CHECK(!skill_find(&ade_list, "epsilon"));
    skills_free(&ade_list);

    // Long descriptions in the index are truncated at ~160 bytes (word boundary + UTF-8 ellipsis).
    SkillList long_list = {};
    Skill ls = {};
    str_copy(ls.name, sizeof(ls.name), "verbose");
    str_copy(ls.description, sizeof(ls.description),
             "This is a deliberately verbose skill description with many words that goes well past the one hundred "
             "and sixty character index limit so we can check clean word-boundary truncation.");
    vec_push(&long_list.items, ls);
    idx.count = 0;
    skills_index_text(&long_list, &idx);
    vec_push(&idx, '\0');
    CHECK(strstr(idx.data, "\xE2\x80\xA6\n") != nullptr);
    CHECK(idx.count < 180 && !strstr(idx.data, "truncation."));
    skills_free(&long_list);
    vec_free(&idx);

    // Only a main root, no other sources: just the project's skills.
    const SkillSources none = { "", "", "" };
    skills_set_sources(&none);
    skills_scan(roots, 1, &list);
    CHECK(list.items.count == 2);
    skills_set_sources(nullptr);
    skills_free(&list);
}

TEST(test_skills_bundled, "skills: bundled skills in the repo parse") {
    char dir[PATH_CAP];
    test_data_path("..\\..\\skills", dir, sizeof(dir));
    SkillList list = {};
    skills_scan_dir(&list, dir, SKILL_BUNDLED);
    static const char* const names[] = { "ade-browser-testing", "git-workflow", "peregrine", "skill-authoring", "windows-from-bash" };
    CHECKF(list.items.count == ARRAY_COUNT(names), "found %u bundled skills in %s", list.items.count, dir);
    for (const char* n : names) {
        const Skill* s = skill_find(&list, n);
        CHECKF(s != nullptr, "bundled skill %s missing", n);
        if (!s) continue;
        const char* folder = strrchr(s->dir, '\\');
        CHECKF(folder && !strcmp(folder + 1, s->name), "%s: name differs from its folder", n);
        const u32 dl = (u32)strlen(s->description);
        CHECKF(dl > 80 && dl <= 1024 && strstr(s->description, "Use "), "%s: description (%u chars) should say when to use it", n, dl);
        CHECKF(!strstr(s->description, ": "), "%s: ': ' in a plain YAML value breaks strict parsers", n);
    }
    skills_free(&list);
}

TEST(test_skill_tool, "skills: skill tool") {
    char base[PATH_CAP], proj[PATH_CAP], sk[PATH_CAP], p[PATH_CAP];
    test_temp_path8("skills-tool", base, sizeof(base));
    snprintf(proj, sizeof(proj), "%s\\proj", base);
    snprintf(sk, sizeof(sk), "%s\\.ade\\skills", proj);
    put_skill(sk, "demo", "demo", "Demo skill", "# Demo\n\nRun scripts/run.py.\n");
    snprintf(p, sizeof(p), "%s\\demo\\scripts\\run.py", sk);
    put_file(p, "print('hi')\n");
    snprintf(p, sizeof(p), "%s\\demo\\reference.md", sk);
    put_file(p, "Reference text\n");
    snprintf(p, sizeof(p), "%s\\demo\\.hidden\\x", sk);
    put_file(p, "x");
    snprintf(p, sizeof(p), "%s\\secret.txt", base);
    put_file(p, "outside");
    put_skill(sk, "bare", "bare", "No other files");

    const SkillSources none = { "", "", "" };
    skills_set_sources(&none);
    ToolCtx ctx = {};
    ctx.root = proj;
    const ToolDef* d = tool_find("skill");
    CHECK(d && (d->flags & TOOL_READONLY));
    if (!d) return;
    ToolResult r = {};
    auto call = [&](const char* json) {
        tool_result_free(&r);
        tool_run(d, &ctx, json, (u32)strlen(json), &r);
        if (g_verbose) printf("skill %s ->%s\n%s\n", json, r.is_error ? " ERROR" : "", r.text.data);
        return r.text.data ? r.text.data : "";
    };
    const char* t = call(R"({"name":"demo"})");
    CHECK(!r.is_error && strstr(t, "Skill demo (folder: ") && strstr(t, "/proj/.ade/skills/demo)\n\n# Demo\n\nRun scripts/run.py."));
    CHECK(!strstr(t, "description:") && !strstr(t, "---"));
    CHECK(strstr(t, "- reference.md") && strstr(t, "- scripts/run.py") && !strstr(t, ".hidden") && !strstr(t, "- SKILL.md"));
    t = call(R"({"name":"bare"})");
    CHECK(!r.is_error && !strstr(t, "Other files"));
    t = call(R"({"name":"Demo","file":"scripts/run.py"})");
    CHECK(!r.is_error && !strcmp(t, "print('hi')\n"));
    t = call(R"({"name":"demo","file":"../../../../secret.txt"})");
    CHECK(r.is_error && strstr(t, "Invalid file"));
    t = call(R"({"name":"demo","file":"missing.md"})");
    CHECK(r.is_error);
    t = call(R"({"name":"nope"})");
    CHECK(r.is_error && strstr(t, "Available skills: bare, demo"));
    t = call(R"({})");
    CHECK(r.is_error);
    ctx.root = base;    // no skills there
    t = call(R"({"name":"demo"})");
    CHECK(r.is_error && strstr(t, "no skills are installed"));
    tool_result_free(&r);
    skills_set_sources(nullptr);
}
