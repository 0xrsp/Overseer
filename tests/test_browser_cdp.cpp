// browser/cdp_msg (envelope scanner), browser/cdp_format (console lines, request log), browser/url_input.
#include "test.h"
#include "browser/cdp_format.h"
#include "browser/cdp_msg.h"
#include "browser/cdp_results.h"
#include "browser/url_input.h"
#include "zc/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool span_is(const char* s, CdpSpan sp, const char* want) {
    return sp.len == strlen(want) && !memcmp(s + sp.off, want, sp.len);
}

TEST(test_browser_cdp_msg, "browser: CDP envelope scanner") {
    CdpMsg m;
    const char* reply = "{\"id\":42,\"result\":{\"nodes\":[{\"a\":\"}]\\\"\"}]},\"sessionId\":\"S1\"}";
    CHECK(cdp_msg_parse(reply, (u32)strlen(reply), &m));
    CHECK(m.has_id && m.id == 42);
    CHECK(span_is(reply, m.result, "{\"nodes\":[{\"a\":\"}]\\\"\"}]}"));
    CHECK(span_is(reply, m.session_id, "S1"));
    CHECK(!m.error.len && !m.method.len);

    const char* err = " { \"id\" : 7 , \"error\" : {\"code\":-32601,\"message\":\"'X.y' wasn't found\"} } ";
    CHECK(cdp_msg_parse(err, (u32)strlen(err), &m));
    CHECK(m.has_id && m.id == 7 && span_is(err, m.error, "{\"code\":-32601,\"message\":\"'X.y' wasn't found\"}"));

    const char* ev = "{\"method\":\"Network.loadingFailed\",\"params\":{\"requestId\":\"1.2\",\"canceled\":false}}";
    CHECK(cdp_msg_parse(ev, (u32)strlen(ev), &m));
    CHECK(!m.has_id && span_is(ev, m.method, "Network.loadingFailed"));
    CHECK(span_is(ev, m.params, "{\"requestId\":\"1.2\",\"canceled\":false}"));

    const char* bad[] = { "", "[]", "{\"id\":1", "{\"id\":1,}", "{\"result\":{]}", "{\"a\":\"x}", "{\"id\" 1}", "nope" };
    for (const char* b : bad) CHECKF(!cdp_msg_parse(b, (u32)strlen(b), &m), "accepted %s", b);
    // Not a plain integer id: no id.
    const char* fid = "{\"id\":-3,\"result\":{}}";
    CHECK(cdp_msg_parse(fid, (u32)strlen(fid), &m) && !m.has_id);
    // Deep nesting is bounded.
    char deep[1200];
    u32 n = 0;
    n += (u32)sprintf(deep, "{\"result\":");
    for (int i = 0; i < 300; ++i) deep[n++] = '[';
    for (int i = 0; i < 300; ++i) deep[n++] = ']';
    deep[n++] = '}';
    CHECK(!cdp_msg_parse(deep, n, &m));
    CHECK(json_skip_value("  123 ,", 7, 0) == 5);
    CHECK(json_skip_value("\"a\\\"b\"x", 7, 0) == 6);
}

static bool console_line(const char* method, const char* params, const char* want) {
    Vec<char> out = {};
    const bool ok = cdp_format_console(method, params, (u32)strlen(params), &out);
    buf_append(&out, "", 1);
    const bool same = ok && !strcmp(out.data, want);
    if (!same) check_failed(__FILE__, __LINE__, "console: got '%s' want '%s'", ok ? out.data : "(false)", want);
    vec_free(&out);
    return same;
}

TEST(test_browser_cdp_console, "browser: console lines") {
    CHECK(console_line("Runtime.consoleAPICalled",
                       "{\"type\":\"log\",\"args\":[{\"type\":\"string\",\"value\":\"test page loaded\"},{\"type\":\"number\",\"value\":42,"
                       "\"description\":\"42\"}],\"executionContextId\":1,\"timestamp\":1796396445591.2,\"stackTrace\":{\"callFrames\":"
                       "[{\"functionName\":\"\",\"scriptId\":\"5\",\"url\":\"http://localhost:5173/signup.html\",\"lineNumber\":24,"
                       "\"columnNumber\":8}]}}",
                       "[log] test page loaded 42 (http://localhost:5173/signup.html:25)"));
    CHECK(console_line("Runtime.consoleAPICalled",
                       "{\"type\":\"warning\",\"args\":[{\"type\":\"object\",\"subtype\":\"null\",\"value\":null},{\"type\":\"undefined\"},"
                       "{\"type\":\"object\",\"className\":\"Object\",\"description\":\"Object\",\"objectId\":\"1\"},{\"type\":\"boolean\","
                       "\"value\":true},{\"type\":\"string\",\"value\":\"two\\nlines\"}]}",
                       "[warn] null undefined Object true two | lines"));
    CHECK(console_line("Runtime.exceptionThrown",
                       "{\"timestamp\":1.0,\"exceptionDetails\":{\"exceptionId\":1,\"text\":\"Uncaught\",\"lineNumber\":11,\"columnNumber\":5,"
                       "\"url\":\"http://localhost:5173/src/app.js\",\"exception\":{\"type\":\"object\",\"subtype\":\"error\",\"className\":"
                       "\"TypeError\",\"description\":\"TypeError: x is undefined\\n    at main (app.js:12:5)\"}}}",
                       "[exception] Uncaught TypeError: x is undefined (http://localhost:5173/src/app.js:12)"));
    CHECK(console_line("Log.entryAdded",
                       "{\"entry\":{\"source\":\"network\",\"level\":\"error\",\"text\":\"Failed to load resource: 404\",\"timestamp\":1,"
                       "\"url\":\"http://localhost:5173/missing.png\"}}",
                       "[error] Failed to load resource: 404 (http://localhost:5173/missing.png:1)"));
    Vec<char> out = {};
    CHECK(!cdp_format_console("Page.loadEventFired", "{}", 2, &out));
    CHECK(!cdp_format_console("Runtime.consoleAPICalled", "{oops", 5, &out));
    CHECK(out.count == 0);
    // Long lines are cut.
    Vec<char> big = {};
    const char* head = "{\"type\":\"log\",\"args\":[{\"type\":\"string\",\"value\":\"";
    buf_append(&big, head, (u32)strlen(head));
    for (int i = 0; i < 5000; ++i) buf_append(&big, "x", 1);
    buf_append(&big, "\"}]}", 4);
    CHECK(cdp_format_console("Runtime.consoleAPICalled", big.data, big.count, &out));
    CHECK(out.count > 1900 && out.count < 2100);
    vec_free(&out);
    vec_free(&big);
}

static void net(NetLog* log, const char* method, const char* params) { net_log_event(log, method, params, (u32)strlen(params)); }

TEST(test_browser_cdp_network, "browser: request log") {
    NetLog* log = (NetLog*)calloc(1, sizeof(NetLog));
    net(log, "Network.requestWillBeSent",
        "{\"requestId\":\"A\",\"loaderId\":\"A\",\"documentURL\":\"http://localhost:5173/\",\"request\":{\"url\":\"http://localhost:5173/\","
        "\"method\":\"GET\",\"headers\":{}},\"timestamp\":1,\"type\":\"Document\"}");
    net(log, "Network.responseReceived", "{\"requestId\":\"A\",\"type\":\"Document\",\"response\":{\"url\":\"http://localhost:5173/\",\"status\":200}}");
    net(log, "Network.loadingFinished", "{\"requestId\":\"A\",\"timestamp\":2,\"encodedDataLength\":1834}");
    net(log, "Network.requestWillBeSent",
        "{\"requestId\":\"B\",\"request\":{\"url\":\"http://localhost:5173/api/items\",\"method\":\"POST\"},\"type\":\"Fetch\"}");
    net(log, "Network.responseReceived", "{\"requestId\":\"B\",\"type\":\"Fetch\",\"response\":{\"status\":500}}");
    net(log, "Network.requestWillBeSent", "{\"requestId\":\"C\",\"request\":{\"url\":\"http://localhost:9/x.js\",\"method\":\"GET\"},\"type\":\"Script\"}");
    net(log, "Network.loadingFailed", "{\"requestId\":\"C\",\"type\":\"Script\",\"errorText\":\"net::ERR_CONNECTION_REFUSED\",\"canceled\":false}");
    net(log, "Network.requestWillBeSent", "{\"requestId\":\"D\",\"request\":{\"url\":\"http://a/old\",\"method\":\"GET\"},\"type\":\"Document\"}");
    net(log, "Network.requestWillBeSent", "{\"requestId\":\"D\",\"request\":{\"url\":\"http://a/new\",\"method\":\"GET\"},\"type\":\"Document\","
                                          "\"redirectResponse\":{\"status\":301}}");
    net(log, "Network.dataReceived", "{\"requestId\":\"D\",\"dataLength\":5}");
    const char* unknown = "{\"requestId\":\"nope\",\"response\":{\"status\":1}}";
    CHECK(!net_log_event(log, "Network.responseReceived", unknown, (u32)strlen(unknown)));
    CHECK(!net_log_event(log, "Network.requestWillBeSent", "{bad", 4));
    CHECK(net_log_pending(log) == 2);   // B (no loadingFinished yet), D's second hop
    Vec<char> out = {};
    net_log_format(log, false, &out);
    buf_append(&out, "", 1);
    const char* expect =
        "GET 200 http://localhost:5173/ (Document, 1834 B)\n"
        "POST 500 http://localhost:5173/api/items (Fetch)\n"
        "GET failed net::ERR_CONNECTION_REFUSED http://localhost:9/x.js (Script)\n"
        "GET 301 http://a/old (Document, 0 B)\n"
        "GET pending http://a/new (Document)\n";
    CHECKF(!strcmp(out.data, expect), "got:\n%s", out.data);
    out.count = 0;
    net_log_format(log, true, &out);
    buf_append(&out, "", 1);
    CHECKF(!strcmp(out.data, "POST 500 http://localhost:5173/api/items (Fetch)\n"
                             "GET failed net::ERR_CONNECTION_REFUSED http://localhost:9/x.js (Script)\n"), "got:\n%s", out.data);
    // Bounded: the oldest entries go.
    for (int i = 0; i < 300; ++i) {
        char p[160];
        snprintf(p, sizeof(p), "{\"requestId\":\"r%d\",\"request\":{\"url\":\"http://x/%d\",\"method\":\"GET\"}}", i, i);
        net(log, "Network.requestWillBeSent", p);
    }
    CHECK(log->count == NET_LOG_MAX);
    vec_free(&out);
    free(log);
}

static bool norm(const char* in, const char* want) {
    char out[256];
    const bool ok = url_normalize_input(in, out, sizeof(out));
    if (!want) return !ok;
    if (!ok || strcmp(out, want) != 0) {
        check_failed(__FILE__, __LINE__, "url '%s': got '%s' want '%s'", in, ok ? out : "(false)", want);
        return false;
    }
    return true;
}

TEST(test_browser_url_input, "browser: address bar input") {
    CHECK(norm("", "about:blank"));
    CHECK(norm("   ", "about:blank"));
    CHECK(norm("example.com", "https://example.com"));
    CHECK(norm("  example.com/a b  ", "https://example.com/a%20b"));
    CHECK(norm("http://x.test/", "http://x.test/"));
    CHECK(norm("HTTPS://X.test", "HTTPS://X.test"));
    CHECK(norm("localhost:5173", "http://localhost:5173"));
    CHECK(norm("localhost", "http://localhost"));
    CHECK(norm("localhostfoo.com", "https://localhostfoo.com"));
    CHECK(norm("127.0.0.1:8080/x", "http://127.0.0.1:8080/x"));
    CHECK(norm("[::1]:3000", "http://[::1]:3000"));
    CHECK(norm("about:version", "about:version"));
    CHECK(norm("data:text/html,<b>hi</b>", "data:text/html,<b>hi</b>"));
    CHECK(norm("C:\\work\\site\\index.html", "file:///C:/work/site/index.html"));
    CHECK(norm("d:/x/y.html", "file:///d:/x/y.html"));
    CHECK(norm("\\\\server\\share\\a.html", "file://server/share/a.html"));
    CHECK(norm("file:///C:/a.html", "file:///C:/a.html"));
    CHECK(norm("javascript:alert(1)", nullptr));
    CHECK(norm(" JavaScript:alert(1)", nullptr));
    char small[8];
    CHECK(!url_normalize_input("example.com", small, sizeof(small)) && small[0] == 0);

    char o[64];
    CHECK(url_origin("https://a.b:8080/x?y#z", o, sizeof(o)) && !strcmp(o, "https://a.b:8080"));
    CHECK(url_origin("HTTP://Host", o, sizeof(o)) && !strcmp(o, "http://Host"));
    CHECK(!url_origin("file:///C:/a", o, sizeof(o)));
    CHECK(!url_origin("about:blank", o, sizeof(o)));
    CHECK(!url_origin("https:///x", o, sizeof(o)));
}

TEST(test_browser_cdp_eval_toon, "browser: cdp_eval_text compacts large uniform JSON values to TOON") {
    Vec<char> payload = {};
    buf_append(&payload, "{\"result\":{\"type\":\"object\",\"value\":[", 36);
    for (u32 i = 0; i < 12; ++i) {
        if (i) buf_append(&payload, ",", 1);
        buf_printf(&payload, "{\"id\":%u,\"label\":\"btn_%u\",\"visible\":true}", i + 1, i + 1);
    }
    buf_append(&payload, "]}}", 3);

    Vec<char> out = {};
    bool err = false;
    cdp_eval_text(payload.data, payload.count, 32 * 1024, &out, &err);
    CHECKF(!err && out.data && strstr(out.data, "[12]{id,label,visible}:\n  1,btn_1,true") != nullptr,
           "got: %s", out.data ? out.data : "(null)");
    CHECK(out.count < payload.count);

    // Small object value (< 256 B) stays raw JSON.
    out.count = 0;
    const char* small = "{\"result\":{\"type\":\"object\",\"value\":{\"x\":1,\"y\":2}}}";
    cdp_eval_text(small, (u32)strlen(small), 1024, &out, &err);
    CHECKF(!err && out.data && !strcmp(out.data, "{\"x\":1,\"y\":2}"), "got: %s", out.data ? out.data : "(null)");
    vec_free(&out);
    vec_free(&payload);
}
