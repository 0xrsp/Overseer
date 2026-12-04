// Pure pieces of the browser MCP tools: key names (browser/keys), event-ring views (browser/cdp_events) and CDP
// results (browser/cdp_results). Fixture tests/data/browser/events_signup.jsonl: the event ring of a CEF 158 tab
// recorded by the ADE_BROWSER_MCP_SCRIPT dev runner on a local test page (load, fetches, console errors, an alert,
// a link to page 2, back from the back / forward cache with its console replay, a refused navigation).
#include "test.h"
#include "browser/cdp_events.h"
#include "browser/cdp_results.h"
#include "browser/keys.h"
#include "core/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char* load_events(u32* len) {
    char path[1024];
    return test_read_file(test_data_path("browser/events_signup.jsonl", path, sizeof(path)), len);
}

static const char* cstr(Vec<char>* v) {
    buf_append(v, "", 1);
    --v->count;
    return v->data;
}

// ---- keys -------------------------------------------------------------------------------------------------

static bool key_is(const char* combo, const char* key, const char* code, u32 vk, const char* text, u8 mods) {
    CdpKey k;
    const bool ok = cdp_key_parse(combo, &k) && !strcmp(k.key, key) && !strcmp(k.code, code) && k.key_code == vk && !strcmp(k.text, text) &&
                    k.modifiers == mods;
    if (!ok)
        check_failed(__FILE__, __LINE__, "key '%s': got key '%s' code '%s' vk %u text '%s' mods %u", combo, k.key, k.code, k.key_code, k.text,
                     k.modifiers);
    return ok;
}

TEST(test_browser_mcp_keys, "browser mcp: key names -> CDP key events") {
    CHECK(key_is("Enter", "Enter", "Enter", 13, "\r", 0));
    CHECK(key_is("enter", "Enter", "Enter", 13, "\r", 0));
    CHECK(key_is("Return", "Enter", "Enter", 13, "\r", 0));
    CHECK(key_is("Tab", "Tab", "Tab", 9, "", 0));
    CHECK(key_is("Shift+Tab", "Tab", "Tab", 9, "", CDP_MOD_SHIFT));
    CHECK(key_is("Esc", "Escape", "Escape", 27, "", 0));
    CHECK(key_is("Down", "ArrowDown", "ArrowDown", 40, "", 0));
    CHECK(key_is("PageUp", "PageUp", "PageUp", 33, "", 0));
    CHECK(key_is("F5", "F5", "F5", 116, "", 0));
    CHECK(key_is("F12", "F12", "F12", 123, "", 0));
    CHECK(key_is("Space", " ", "Space", 32, " ", 0));
    CHECK(key_is(" ", " ", "Space", 32, " ", 0));
    CHECK(key_is("a", "a", "KeyA", 65, "a", 0));
    CHECK(key_is("A", "A", "KeyA", 65, "A", 0));
    CHECK(key_is("Shift+a", "A", "KeyA", 65, "A", CDP_MOD_SHIFT));
    CHECK(key_is("Ctrl+A", "a", "KeyA", 65, "", CDP_MOD_CTRL));
    CHECK(key_is("control+shift+ArrowLeft", "ArrowLeft", "ArrowLeft", 37, "", CDP_MOD_CTRL | CDP_MOD_SHIFT));
    CHECK(key_is("Ctrl + Shift + z", "Z", "KeyZ", 90, "", CDP_MOD_CTRL | CDP_MOD_SHIFT));
    CHECK(key_is("Cmd+k", "k", "KeyK", 75, "", CDP_MOD_META));
    CHECK(key_is("Alt+F4", "F4", "F4", 115, "", CDP_MOD_ALT));
    CHECK(key_is("1", "1", "Digit1", 49, "1", 0));
    CHECK(key_is("Shift+1", "!", "Digit1", 49, "!", CDP_MOD_SHIFT));
    CHECK(key_is("!", "!", "Digit1", 49, "!", 0));
    CHECK(key_is("+", "+", "Equal", 187, "+", 0));
    CHECK(key_is("Ctrl++", "+", "Equal", 187, "", CDP_MOD_CTRL));
    CHECK(key_is("Shift+/", "?", "Slash", 191, "?", CDP_MOD_SHIFT));
    CHECK(key_is("\xC3\xA9", "\xC3\xA9", "", 0, "\xC3\xA9", 0));    // é
    CHECK(key_is("Shift", "Shift", "ShiftLeft", 16, "", 0));

    CdpKey k;
    const char* bad[] = { "", "Ctrl+", "Hyper+Q", "F0", "F25", "Fx", "Enterr", "ab", "Ctrl+Hyper+a", "\x01", "\xC3", "\xE2\x82" };
    for (const char* b : bad) CHECKF(!cdp_key_parse(b, &k), "accepted '%s'", b);
    char longkey[100];
    memset(longkey, 'a', 99);
    longkey[99] = 0;
    CHECK(!cdp_key_parse(longkey, &k));
    CHECK(!cdp_key_parse(nullptr, &k));

    Vec<char> p = {};
    cdp_key_parse("Enter", &k);
    cdp_key_event_params(&k, true, &p);
    CHECKF(!strcmp(p.data, "{\"type\":\"keyDown\",\"modifiers\":0,\"windowsVirtualKeyCode\":13,\"nativeVirtualKeyCode\":13,\"key\":\"Enter\","
                           "\"code\":\"Enter\",\"text\":\"\\r\",\"unmodifiedText\":\"\\r\"}"), "got %s", p.data);
    cdp_key_event_params(&k, false, &p);
    CHECKF(!strcmp(p.data, "{\"type\":\"keyUp\",\"modifiers\":0,\"windowsVirtualKeyCode\":13,\"nativeVirtualKeyCode\":13,\"key\":\"Enter\","
                           "\"code\":\"Enter\"}"), "got %s", p.data);
    cdp_key_parse("Ctrl+A", &k);
    cdp_key_event_params(&k, true, &p);
    CHECKF(!strcmp(p.data, "{\"type\":\"rawKeyDown\",\"modifiers\":2,\"windowsVirtualKeyCode\":65,\"nativeVirtualKeyCode\":65,\"key\":\"a\","
                           "\"code\":\"KeyA\"}"), "got %s", p.data);
    cdp_key_parse("\"", &k);    // escaped in JSON
    cdp_key_event_params(&k, true, &p);
    CHECKF(strstr(p.data, "\"key\":\"\\\"\"") && strstr(p.data, "\"code\":\"Quote\""), "got %s", p.data);
    vec_free(&p);
}

// ---- event lines ------------------------------------------------------------------------------------------

TEST(test_browser_mcp_event_lines, "browser mcp: event ring lines") {
    u32 len = 0;
    char* ev = load_events(&len);
    CHECK(ev != nullptr);
    if (!ev) return;
    CdpEventLine e;
    u32 n = 0, pos = 0;
    u64 prev = 0;
    bool ordered = true;
    while (cdp_event_next(ev, len, &pos, &e)) {
        if (!n) CHECK(e.seq == 1 && !strcmp(e.method, "Network.policyUpdated") && e.time_ms > 0);
        ordered = ordered && e.seq > prev;
        prev = e.seq;
        ++n;
    }
    CHECKF(n == 43 && ordered, "lines %u", n);
    free(ev);

    // Malformed / truncated / unrelated lines are skipped; params null kept.
    const char* mixed =
        "garbage\n"
        "{\"seq\":5,\"tab\":1,\"time\":9,\"method\":\"Runtime.consoleAPICalled\",\"params\":null,\"truncated\":true}\n"
        "{\"seq\":6,\"method\":\"X\"}\n"                                  // no params
        "{\"seq\":7,\"method\":\"X.y\",\"params\":{\"a\":[1,2}\n"         // broken
        "\n"
        "{\"tab\":1,\"method\":\"X.z\",\"params\":{}}\n"                  // no seq
        "{\"seq\":8,\"tab\":1,\"time\":10,\"method\":\"Page.loadEventFired\",\"params\":{\"timestamp\":1}}";
    pos = 0;
    n = 0;
    u64 seqs[4] = {};
    while (cdp_event_next(mixed, (u32)strlen(mixed), &pos, &e) && n < 4) {
        if (e.seq == 5) CHECK(e.params_len == 4 && !memcmp(e.params, "null", 4));
        seqs[n++] = e.seq;
    }
    CHECKF(n == 2 && seqs[0] == 5 && seqs[1] == 8, "n %u", n);
    pos = 0;
    CHECK(!cdp_event_next(nullptr, 0, &pos, &e));
}

// ---- console ----------------------------------------------------------------------------------------------

TEST(test_browser_mcp_console, "browser mcp: console since-last, levels, replay, budget") {
    u32 len = 0;
    char* ev = load_events(&len);
    CHECK(ev != nullptr);
    if (!ev) return;
    Vec<char> out = {};
    ConsoleSummary s = {};
    console_collect(ev, len, 0, CON_INFO, 32 * 1024, &out, &s);
    const char* want =
        "[log] test page loaded 42 (http://127.0.0.1:8765/index.html:45)\n"
        "[warn] a warning (http://127.0.0.1:8765/index.html:46)\n"
        "[error] Something broke Object (http://127.0.0.1:8765/index.html:61)\n"
        "[exception] Uncaught ReferenceError: undefinedFunction is not defined (http://127.0.0.1:8765/index.html:64)\n";
    CHECKF(!strcmp(cstr(&out), want), "got:\n%s", out.data);
    CHECKF(s.shown == 4 && s.filtered == 1 && s.errors == 2 && s.warnings == 1 && s.omitted == 0 && s.last_seq == 21,
           "shown %u filtered %u errors %u warnings %u last %llu", s.shown, s.filtered, s.errors, s.warnings, (unsigned long long)s.last_seq);

    // Since seq 21 the only console events are the back / forward cache replay (seq 33-37): nothing new.
    out.count = 0;
    s = {};
    s.last_seq = 21;
    console_collect(ev, len, 21, CON_DEBUG, 32 * 1024, &out, &s);
    CHECKF(out.count == 0 && s.shown == 0 && s.errors == 0 && s.last_seq == 21, "replay shown: %s", cstr(&out));

    // Errors only, after the load.
    out.count = 0;
    console_collect(ev, len, 17, CON_ERROR, 32 * 1024, &out, &s);
    CHECKF(s.shown == 2 && s.filtered == 0 && !strncmp(cstr(&out), "[error] Something broke", 23), "got %s", out.data);

    // Debug shows everything; a tiny budget cuts after the first line.
    out.count = 0;
    console_collect(ev, len, 0, CON_DEBUG, 32 * 1024, &out, &s);
    CHECKF(s.shown == 5 && strstr(cstr(&out), "[debug] debug detail"), "shown %u", s.shown);
    out.count = 0;
    console_collect(ev, len, 0, CON_INFO, 80, &out, &s);
    CHECKF(s.shown == 1 && s.omitted == 3 && s.errors == 2, "shown %u omitted %u", s.shown, s.omitted);
    free(ev);

    // Identical consecutive messages fold; distinct timestamps keep them apart from replays.
    const char* rep =
        "{\"seq\":1,\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"log\",\"timestamp\":1.5,\"args\":[{\"type\":\"string\",\"value\":\"tick\"}]}}\n"
        "{\"seq\":2,\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"log\",\"timestamp\":1.6,\"args\":[{\"type\":\"string\",\"value\":\"tick\"}]}}\n"
        "{\"seq\":3,\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"log\",\"timestamp\":1.7,\"args\":[{\"type\":\"string\",\"value\":\"tick\"}]}}\n"
        "{\"seq\":4,\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"error\",\"timestamp\":1.8,\"args\":[{\"type\":\"string\",\"value\":\"boom\"}]}}\n"
        "{\"seq\":5,\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"log\",\"timestamp\":1.5,\"args\":[{\"type\":\"string\",\"value\":\"tick\"}]}}\n"
        "{\"seq\":6,\"method\":\"Runtime.consoleAPICalled\",\"params\":null,\"truncated\":true}\n"
        "{\"seq\":7,\"method\":\"Network.loadingFinished\",\"params\":{\"requestId\":\"1\"}}\n";
    out.count = 0;
    s = {};
    console_collect(rep, (u32)strlen(rep), 0, CON_INFO, 4096, &out, &s);
    CHECKF(!strcmp(cstr(&out), "[log] tick (\xC3\x97" "3)\n[error] boom\n[log] (message too large to show)\n"), "got:\n%s", out.data);
    CHECKF(s.shown == 3 && s.errors == 1 && s.last_seq == 6, "shown %u errors %u last %llu", s.shown, s.errors, (unsigned long long)s.last_seq);
    vec_free(&out);

    u8 lv = 0;
    CHECK(console_level_parse("warn", &lv) && lv == CON_WARNING);
    CHECK(console_level_parse("ERROR", &lv) && lv == CON_ERROR);
    CHECK(console_level_parse("all", &lv) && lv == CON_DEBUG);
    CHECK(!console_level_parse("loud", &lv) && !console_level_parse(nullptr, &lv));
}

// ---- network ----------------------------------------------------------------------------------------------

TEST(test_browser_mcp_network, "browser mcp: request log since-last, failures, pending") {
    u32 len = 0;
    char* ev = load_events(&len);
    CHECK(ev != nullptr);
    if (!ev) return;
    Vec<char> out = {};
    NetSummary s = {};
    net_collect(ev, len, 0, false, 32 * 1024, &out, &s);
    const char* all =
        "GET 200 http://127.0.0.1:8765/index.html (Document, 4537 B)\n"
        "GET 404 http://127.0.0.1:8765/favicon.ico (Other, 646 B)\n"
        "GET 200 http://127.0.0.1:8765/data.json (Fetch, 214 B)\n"
        "GET 404 http://127.0.0.1:8765/missing.png (Fetch, 646 B)\n"
        "GET failed net::ERR_UNSAFE_PORT http://127.0.0.1:9/nothing (Fetch)\n"
        "GET 200 http://127.0.0.1:8765/page2.html (Document, 362 B)\n"
        "GET failed net::ERR_UNSAFE_PORT http://127.0.0.1:9/ (Document)\n";
    CHECKF(!strcmp(cstr(&out), all), "got:\n%s", out.data);
    CHECKF(s.total == 7 && s.failed == 4 && s.shown == 7 && s.last_seq == 43, "total %u failed %u last %llu", s.total, s.failed,
           (unsigned long long)s.last_seq);

    // Since seq 15 (data.json was requested at 15, answered at 16-17): later requests only.
    out.count = 0;
    net_collect(ev, len, 15, false, 32 * 1024, &out, &s);
    CHECKF(s.total == 4 && !strncmp(cstr(&out), "GET 404 http://127.0.0.1:8765/missing.png", 41), "total %u:\n%s", s.total, out.data);
    // Since 14: data.json included with its later status.
    out.count = 0;
    net_collect(ev, len, 14, true, 32 * 1024, &out, &s);
    CHECKF(s.total == 5 && s.failed == 3 && s.shown == 3, "total %u failed %u shown %u", s.total, s.failed, s.shown);
    CHECK(!strstr(cstr(&out), "data.json") && strstr(out.data, "missing.png"));
    // Nothing after the end.
    out.count = 0;
    net_collect(ev, len, 43, false, 32 * 1024, &out, &s);
    CHECK(s.total == 0 && out.count == 0);
    // Byte budget: the rest is summarized.
    out.count = 0;
    net_collect(ev, len, 0, false, 130, &out, &s);
    CHECKF(s.shown == 2 && strstr(cstr(&out), "[5 more requests not shown]\n"), "got:\n%s", out.data);

    CHECK(net_pending(ev, len, 0) == 0);
    CHECK(cdp_last_main_navigation(ev, len) == 41);
    free(ev);

    const char* pend =
        "{\"seq\":1,\"method\":\"Network.requestWillBeSent\",\"params\":{\"requestId\":\"a\",\"request\":{\"url\":\"http://x/old\",\"method\":\"GET\"}}}\n"
        "{\"seq\":2,\"method\":\"Page.frameNavigated\",\"params\":{\"frame\":{\"id\":\"F\",\"url\":\"http://x/\"}}}\n"
        "{\"seq\":3,\"method\":\"Page.frameNavigated\",\"params\":{\"frame\":{\"id\":\"C\",\"parentId\":\"F\",\"url\":\"http://x/frame\"}}}\n"
        "{\"seq\":4,\"method\":\"Network.requestWillBeSent\",\"params\":{\"requestId\":\"b\",\"request\":{\"url\":\"http://x/api\",\"method\":\"POST\"},\"type\":\"Fetch\"}}\n"
        "{\"seq\":5,\"method\":\"Network.requestWillBeSent\",\"params\":{\"requestId\":\"c\",\"request\":{\"url\":\"http://x/events\",\"method\":\"GET\"},\"type\":\"EventSource\"}}\n";
    const u32 pl = (u32)strlen(pend);
    CHECK(cdp_last_main_navigation(pend, pl) == 2);
    CHECK(net_pending(pend, pl, 0) == 2);       // a + b (the stream doesn't count)
    CHECK(net_pending(pend, pl, 2) == 1);       // b
    vec_free(&out);
}

TEST(test_browser_mcp_lifecycle, "browser mcp: dialogs, load, document failures") {
    u32 len = 0;
    char* ev = load_events(&len);
    CHECK(ev != nullptr);
    if (!ev) return;
    char type[32], msg[64], err[64];
    u64 seq = 0;
    CHECK(cdp_dialog_opened(ev, len, 0, type, sizeof(type), msg, sizeof(msg), &seq) && !strcmp(type, "alert") &&
          !strcmp(msg, "Hello from the page") && seq == 25);
    CHECK(!cdp_dialog_opened(ev, len, 25, type, sizeof(type), msg, sizeof(msg), &seq));
    CHECK(cdp_dialog_opened(ev, len, 0, type, sizeof(type), msg, 6, &seq) && !strcmp(msg, "Hello"));     // bounded
    CHECK(cdp_load_fired(ev, len, 31) && !cdp_load_fired(ev, len, 32));
    CHECK(!cdp_document_failed(ev, len, 0, err, sizeof(err)) || !strcmp(err, "net::ERR_UNSAFE_PORT"));
    CHECK(cdp_document_failed(ev, len, 38, err, sizeof(err)) && !strcmp(err, "net::ERR_UNSAFE_PORT"));
    CHECK(!cdp_document_failed(ev, len, 40, err, sizeof(err)));
    CHECK(!cdp_document_failed(ev, len, 21, err, 8) || !strcmp(err, "net::ER"));
    free(ev);
    // Canceled document loads (superseded navigations) aren't failures.
    const char* c = "{\"seq\":1,\"method\":\"Network.loadingFailed\",\"params\":{\"requestId\":\"1\",\"type\":\"Document\",\"errorText\":\"net::ERR_ABORTED\",\"canceled\":true}}";
    CHECK(!cdp_document_failed(c, (u32)strlen(c), 0, err, sizeof(err)));
}

// ---- CDP results ------------------------------------------------------------------------------------------

TEST(test_browser_mcp_results, "browser mcp: box model, layout, node labels") {
    // Recorded DOM.getBoxModel of the email field (CEF 158, 125 % DPI).
    const char* box =
        "{\"model\":{\"content\":[64.0625,115.875,226.46250915527344,115.875,226.46250915527344,131.875,64.0625,131.875],"
        "\"padding\":[62.0625,114.875,228.46250915527344,114.875,228.46250915527344,132.875,62.0625,132.875],"
        "\"border\":[60.462501525878906,113.2750015258789,230.0625,113.2750015258789,230.0625,134.47500610351562,60.462501525878906,134.47500610351562],"
        "\"margin\":[60.462501525878906,113.2750015258789,230.0625,113.2750015258789,230.0625,134.47500610351562,60.462501525878906,134.47500610351562],"
        "\"width\":170,\"height\":21}}";
    CdpRect r;
    CHECK(cdp_box_rect(box, (u32)strlen(box), false, &r) && r.x == 64.0625 && r.y == 115.875 && r.w > 162.39 && r.w < 162.41 && r.h == 16.0);
    CHECK(cdp_box_rect(box, (u32)strlen(box), true, &r) && r.x > 60.46 && r.x < 60.47 && r.w > 169.59 && r.w < 169.61);
    const char* zero = "{\"model\":{\"content\":[5,5,5,5,5,5,5,5]}}";
    const char* short_q = "{\"model\":{\"content\":[1,2,3,4]}}";
    const char* strs = "{\"model\":{\"content\":[\"a\",1,3,1,3,4,1,4]}}";
    CHECK(!cdp_box_rect(zero, (u32)strlen(zero), false, &r));
    CHECK(!cdp_box_rect(short_q, (u32)strlen(short_q), false, &r));
    CHECK(!cdp_box_rect(strs, (u32)strlen(strs), false, &r));
    CHECK(!cdp_box_rect("{oops", 5, false, &r));

    const char* lm =
        "{\"layoutViewport\":{\"pageX\":0,\"pageY\":0,\"clientWidth\":606,\"clientHeight\":897},\"cssLayoutViewport\":{\"pageX\":0,\"pageY\":0,"
        "\"clientWidth\":484,\"clientHeight\":717},\"cssVisualViewport\":{\"offsetX\":0,\"offsetY\":0,\"pageX\":0,\"pageY\":120.5,"
        "\"clientWidth\":484.8000183105469,\"clientHeight\":717.6000366210938,\"scale\":1,\"zoom\":1},\"cssContentSize\":{\"x\":0,\"y\":0,"
        "\"width\":484,\"height\":2061}}";
    CdpLayout l;
    CHECK(cdp_layout_metrics(lm, (u32)strlen(lm), &l) && l.page_y == 120.5 && l.view_w > 484.7 && l.content_h == 2061);
    CHECK(!cdp_layout_metrics("{\"cssVisualViewport\":{}}", 24, &l));

    char label[96];
    const char* input =
        "{\"node\":{\"nodeId\":0,\"backendNodeId\":3,\"nodeType\":1,\"nodeName\":\"INPUT\",\"localName\":\"input\",\"nodeValue\":\"\","
        "\"childNodeCount\":0,\"attributes\":[\"id\",\"email\",\"type\",\"email\",\"name\",\"email\",\"required\",\"\"]}}";
    CHECK(cdp_node_label(input, (u32)strlen(input), label, sizeof(label)) && !strcmp(label, "<input#email type=email name=email>"));
    const char* a = "{\"node\":{\"nodeType\":1,\"nodeName\":\"A\",\"localName\":\"a\",\"attributes\":[\"href\",\"page2.html\"]}}";
    CHECK(cdp_node_label(a, (u32)strlen(a), label, sizeof(label)) && !strcmp(label, "<a href=page2.html>"));
    const char* t = "{\"node\":{\"nodeType\":3,\"nodeName\":\"#text\",\"nodeValue\":\"Say \\\"hi\\\"\\nnow and then and again and again and again\"}}";
    CHECKF(cdp_node_label(t, (u32)strlen(t), label, sizeof(label)) && !strcmp(label, "text \"Say 'hi' now and then and again and agai\xE2\x80\xA6\""),
           "got %s", label);
    const char* odd = "{\"node\":{\"nodeType\":1,\"localName\":\"div\",\"attributes\":[\"id\"]}}";     // odd attribute list
    CHECK(cdp_node_label(odd, (u32)strlen(odd), label, sizeof(label)) && !strcmp(label, "<div>"));
    char tiny[8];
    CHECK(cdp_node_label(input, (u32)strlen(input), tiny, sizeof(tiny)) && strlen(tiny) < sizeof(tiny));
    CHECK(!cdp_node_label("{\"node\":{}}", 11, label, sizeof(label)));
}

static bool eval_is(const char* json, u32 max, const char* want, bool want_err) {
    Vec<char> out = {};
    bool err = false;
    cdp_eval_text(json, (u32)strlen(json), max, &out, &err);
    const bool ok = out.data && !strcmp(out.data, want) && err == want_err;
    if (!ok) check_failed(__FILE__, __LINE__, "eval %s: got '%s' err %d", json, out.data ? out.data : "(null)", err);
    vec_free(&out);
    return ok;
}

TEST(test_browser_mcp_eval, "browser mcp: eval results, errors, caps") {
    CHECK(eval_is("{\"result\":{\"type\":\"string\",\"value\":\"Welcome \\\"ada\\\"\"}}", 100, "Welcome \"ada\"", false));
    CHECK(eval_is("{\"result\":{\"type\":\"number\",\"value\":42,\"description\":\"42\"}}", 100, "42", false));
    CHECK(eval_is("{\"result\":{\"type\":\"object\",\"value\":{\"a\":[1,2],\"b\":\"x\"}}}", 100, "{\"a\":[1,2],\"b\":\"x\"}", false));
    CHECK(eval_is("{\"result\":{\"type\":\"object\",\"subtype\":\"null\",\"value\":null}}", 100, "null", false));
    CHECK(eval_is("{\"result\":{\"type\":\"boolean\",\"value\":true}}", 100, "true", false));
    CHECK(eval_is("{\"result\":{\"type\":\"undefined\"}}", 100, "undefined", false));
    CHECK(eval_is("{\"result\":{\"type\":\"number\",\"unserializableValue\":\"-0\",\"description\":\"-0\"}}", 100, "-0", false));
    CHECK(eval_is("{\"result\":{\"type\":\"object\",\"subtype\":\"node\",\"description\":\"input#email\",\"value\":{}}}", 100, "input#email", false));
    CHECK(eval_is("{\"result\":{\"type\":\"function\",\"description\":\"function f() {}\"}}", 100, "function f() {}", false));
    // Recorded: throw new TypeError('bad thing').
    CHECK(eval_is("{\"result\":{\"type\":\"object\",\"subtype\":\"error\",\"className\":\"TypeError\",\"description\":\"TypeError: bad thing\\n    at <anonymous>:1:7\","
                  "\"objectId\":\"-1.2.1\"},\"exceptionDetails\":{\"exceptionId\":1,\"text\":\"Uncaught\",\"lineNumber\":0,\"columnNumber\":0,\"scriptId\":\"7\","
                  "\"exception\":{\"type\":\"object\",\"subtype\":\"error\",\"className\":\"TypeError\",\"description\":\"TypeError: bad thing\\n    at <anonymous>:1:7\"}}}",
                  200, "TypeError: bad thing\n    at <anonymous>:1:7", true));
    CHECK(eval_is("{\"exceptionDetails\":{\"text\":\"Uncaught\",\"exception\":{\"type\":\"string\",\"value\":\"plain\"}}}", 100, "plain", true));
    CHECK(eval_is("{nope", 100, "(unreadable result)", true));
    CHECK(eval_is("{}", 100, "(no result)", false));
    // Capped on a code point boundary with a note.
    Vec<char> big = {};
    buf_printf(&big, "{\"result\":{\"type\":\"string\",\"value\":\"");
    for (int i = 0; i < 100; ++i) buf_append(&big, "\xC3\xA9", 2);
    buf_append(&big, "\"}}", 4);
    CHECK(eval_is(big.data, 11, "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\n[result cut at 11 bytes]", false));
    vec_free(&big);

    char msg[128];
    bool stale = false;
    const char* gone = "{\"code\":-32000,\"message\":\"No node found for given backend id\"}";
    cdp_error_text(gone, (u32)strlen(gone), msg, sizeof(msg), &stale);
    CHECK(stale && !strcmp(msg, "No node found for given backend id"));
    const char* gone2 = "{\"code\":-32000,\"message\":\"Node with given id does not belong to the document\"}";
    cdp_error_text(gone2, (u32)strlen(gone2), msg, sizeof(msg), &stale);
    CHECK(stale);
    const char* other = "{\"code\":-32602,\"message\":\"Invalid parameters\",\"data\":\"Failed to deserialize params.x\"}";
    cdp_error_text(other, (u32)strlen(other), msg, sizeof(msg), &stale);
    CHECK(!stale && !strcmp(msg, "Invalid parameters (Failed to deserialize params.x)"));
    cdp_error_text("{\"message\":\"timeout\"}", 21, msg, sizeof(msg), &stale);
    CHECK(!stale && !strcmp(msg, "timeout"));
    cdp_error_text("[1]", 3, msg, sizeof(msg), nullptr);
    CHECK(!strcmp(msg, "unknown error"));
}

TEST(test_browser_mcp_caps, "browser mcp: text caps, screenshot sizing, PNG size, JS strings") {
    Vec<char> v = {};
    buf_printf(&v, "head:");
    for (int i = 0; i < 10; ++i) buf_append(&v, "\xE2\x82\xAC", 3);     // €
    CHECK(text_cap(&v, 5, 7, "+cut") && !strcmp(v.data, "head:\xE2\x82\xAC\xE2\x82\xAC+cut"));
    CHECK(!text_cap(&v, 5, 100, "+cut"));
    CHECK(!text_cap(&v, 1000, 1, nullptr));
    vec_free(&v);

    CHECK(shot_scale(800, 600, 1568, 1568ull * 1000) == 1.0);
    f64 s = shot_scale(606, 2577, 1568, 1568ull * 1000);                  // recorded full page at 125 %
    CHECK(s < 0.61 && s > 0.60 && (u32)(2577 * s) <= 1568);
    s = shot_scale(3000, 2000, 1568, 1568ull * 1000);
    CHECK(3000 * s <= 1568.001 && 3000 * s * 2000 * s <= 1568.0 * 1000 + 1);
    s = shot_scale(1500, 1500, 1568, 1568ull * 1000);
    CHECK(1500 * s * 1500 * s <= 1568.0 * 1000 + 1 && s < 1.0);
    CHECK(shot_scale(0, 10, 1568, 0) == 1.0);

    u32 w = 0, h = 0;
    const char* png = "iVBORw0KGgoAAAANSUhEUgAAAJAAAACQAQMAAADdiHD7AAAABlBMVEUAAABTU1OoaSf/AAAAAXRSTlMAQObYZgAAAFJJREFUeF7t0cENgDAMQ9FwYgxG6WjpaIzCCAxQxVggFuDiCvlLOeRdHR9yzjncHVoq3npu+wQUrUuJHylSTmBaespJyJQoObUeyxDQb3bEm5Au81c0pSCD8HYAAAAASUVORK5CYII=";
    CHECK(png_size_b64(png, (u32)strlen(png), &w, &h) && w == 144 && h == 144);
    CHECK(!png_size_b64(png, 20, &w, &h));
    CHECK(!png_size_b64("/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8U", 64, &w, &h));     // JPEG
    CHECK(!png_size_b64("iVBORw0KGgo!AAANSUhEUgAAAJAAAACQAQMA", 36, &w, &h));

    Vec<char> js = {};
    js_string(&js, "a\"b\\c\n</script>\xE2\x80\xA8");
    buf_append(&js, "", 1);
    CHECKF(js.data && js.data[0] == '"' && strstr(js.data, "a\\\"b\\\\c\\n") && js.data[js.count - 2] == '"', "got %s", js.data);
    JsonDoc d = {};
    CHECK(json_parse(&d, js.data, js.count - 1) && !strcmp(json_str(&d, 0), "a\"b\\c\n</script>\xE2\x80\xA8"));
    json_free(&d);
    vec_free(&js);
}
