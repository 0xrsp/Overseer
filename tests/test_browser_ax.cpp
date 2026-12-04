// browser/ax_snapshot: Accessibility.getFullAXTree → compact text. Fixtures: tests/data/browser/*_axtree.json
// (signup: recorded from CEF 158 on a local form page; dashboard: hand-written, with ignored nodes, a cycle and a
// missing child).
#include "test.h"
#include "browser/ax_snapshot.h"
#include <stdlib.h>
#include <string.h>

static char* load(const char* name, u32* len) {
    char path[1024];
    return test_read_file(test_data_path(name, path, sizeof(path)), len);
}

static bool has_line(const Vec<char>& out, const char* line) {
    const size_t n = strlen(line);
    for (const char* p = out.data; p && (p = strstr(p, line)) != nullptr; p += n)
        if ((p == out.data || p[-1] == '\n') && (p[n] == '\n' || p[n] == 0)) return true;
    return false;
}

TEST(test_browser_ax_dashboard, "browser: AX snapshot (hand-written tree)") {
    u32 len = 0;
    char* json = load("browser/dashboard_axtree.json", &len);
    CHECK(json != nullptr);
    if (!json) return;
    Vec<char> out = {};
    AxSnapshotStats st;
    char err[128];
    CHECK(ax_snapshot_build(json, len, nullptr, &out, &st, err, sizeof(err)));
    const char* expect =
        "- navigation \"Main\" [ref=e7]\n"
        "  - link \"Home\" [ref=e8]\n"
        "  - link \"Settings\" [focused] [ref=e10]\n"
        "- main [ref=e20]\n"
        "  - heading \"Overview\" [level=1] [ref=e21]\n"
        "  - text: 3 builds failed \"today\"\\nsee log\n"
        "  - button \"Retry all\" [disabled] [ref=e25]\n"
        "  - group \"Filters\" [ref=e30]\n"
        "    - checkbox \"Only mine\" [checked=mixed] [ref=e31]\n"
        "    - searchbox \"Search builds\" [ref=e32]: deploy\n"
        "    - button \"Status\" [collapsed] [ref=e33]\n"
        "    - slider \"Days\" [ref=e34]: 7\n"
        "  - table \"Recent builds\" [ref=e35]\n"
        "    - row \"#812 main failed\" [ref=e36]\n"
        "      - cell \"#812\" [ref=e37]\n"
        "      - cell [ref=e38]: main failed\n"
        "- dialog \"Confirm delete\" [modal] [ref=e40]\n"
        "  - button \"Delete\" [pressed] [ref=e42]\n";
    CHECKF(out.data && !strcmp(out.data, expect), "got:\n%s", out.data ? out.data : "(null)");
    CHECKF(st.nodes == 27 && st.refs == 17 && !st.truncated, "nodes %u refs %u", st.nodes, st.refs);
    vec_free(&out);
    free(json);
}

TEST(test_browser_ax_signup, "browser: AX snapshot (recorded CEF tree)") {
    u32 len = 0;
    char* json = load("browser/signup_axtree.json", &len);
    CHECK(json != nullptr);
    if (!json) return;
    Vec<char> out = {};
    AxSnapshotStats st;
    char err[128];
    CHECK(ax_snapshot_build(json, len, nullptr, &out, &st, err, sizeof(err)));
    CHECK(has_line(out, "- heading \"Browser panel test\" [level=1] [ref=e12]"));
    CHECK(has_line(out, "  - textbox \"Email\" [required] [ref=e2]: ada@example.com"));
    CHECK(has_line(out, "  - combobox \"Plan\" [collapsed] [ref=e5]: Pro"));
    CHECK(has_line(out, "      - option \"Pro\" [selected] [ref=e34]"));
    CHECK(has_line(out, "  - checkbox \"Send me updates\" [checked] [ref=e38]"));
    CHECK(has_line(out, "  - text: Email"));
    CHECK(has_line(out, "  - listitem [ref=e51]: First item"));
    CHECK(has_line(out, "    - link \"More info\" [ref=e47]"));
    // Redundant text (a field's value, a link's name), list markers, the empty status paragraph: gone.
    CHECK(!strstr(out.data, "- text: ada@example.com"));
    CHECK(!strstr(out.data, "- text: More info"));
    CHECK(!strstr(out.data, "ListMarker"));
    CHECK(!strstr(out.data, "LabelText"));
    CHECK(!strstr(out.data, "[ref=e8]"));
    CHECK(!strstr(out.data, "RootWebArea"));
    CHECKF(st.nodes == 78 && st.lines > 20 && st.lines < 40, "nodes %u lines %u\n%s", st.nodes, st.lines, out.data);

    // Budget: cut at a line boundary with a marker.
    Vec<char> small = {};
    AxSnapshotOptions opt;
    opt.max_bytes = 200;
    CHECK(ax_snapshot_build(json, len, &opt, &small, &st, err, sizeof(err)));
    CHECK(st.truncated && small.count < 320);
    CHECK(small.data && strstr(small.data, "\n[snapshot truncated]\n"));
    // Depth limit.
    Vec<char> flat = {};
    opt = AxSnapshotOptions();
    opt.max_depth = 0;
    CHECK(ax_snapshot_build(json, len, &opt, &flat, &st, err, sizeof(err)));
    CHECK(flat.data && !strstr(flat.data, "\n  - "));
    vec_free(&out);
    vec_free(&small);
    vec_free(&flat);
    free(json);
}

TEST(test_browser_ax_malformed, "browser: AX snapshot rejects malformed input") {
    Vec<char> out = {};
    char err[128];
    const char* bad[] = { "", "{", "[]", "{\"nodes\":{}}", "{\"result\":{\"nodes\":[{\"nodeId\":\"1\"", "nul" };
    for (const char* b : bad) {
        CHECKF(!ax_snapshot_build(b, (u32)strlen(b), nullptr, &out, nullptr, err, sizeof(err)), "accepted %s", b);
        CHECK(err[0] != 0);
    }
    // Odd but valid shapes degrade quietly: non-object nodes, missing fields, self cycles.
    const char* odd = "{\"nodes\":[1,\"x\",{\"nodeId\":\"1\",\"childIds\":[\"1\",\"2\"]},{\"nodeId\":\"2\",\"parentId\":\"1\","
                      "\"role\":{\"value\":\"button\"},\"name\":{\"value\":\"Go\"},\"backendDOMNodeId\":5,\"childIds\":[\"1\"]}]}";
    CHECK(ax_snapshot_build(odd, (u32)strlen(odd), nullptr, &out, nullptr, err, sizeof(err)));
    CHECKF(out.data && !strcmp(out.data, "- button \"Go\" [ref=e5]\n"), "got %s", out.data ? out.data : "(null)");
    vec_free(&out);
}

TEST(test_browser_ax_ref, "browser: element refs") {
    u64 id = 0;
    CHECK(ax_ref_parse("e12", &id) && id == 12);
    CHECK(ax_ref_parse("[ref=e7]", &id) && id == 7);
    CHECK(ax_ref_parse("ref=e123456", &id) && id == 123456);
    CHECK(!ax_ref_parse("e", &id));
    CHECK(!ax_ref_parse("e0", &id));
    CHECK(!ax_ref_parse("x12", &id));
    CHECK(!ax_ref_parse("e12x", &id));
    CHECK(!ax_ref_parse("e99999999999999999999999", &id));
    CHECK(!ax_ref_parse(nullptr, &id));
}
