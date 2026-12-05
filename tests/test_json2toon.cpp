// json2toon: JSON -> TOON encoder and savings gate (src/text/json2toon.h).
#include "text/json2toon.h"
#include "zc/json.h"
#include "test.h"
#include <stdio.h>
#include <string.h>

namespace {

void check_toon(const char* json, const char* want) {
    Vec<char> out = {};
    const bool ok = json_to_toon(json, (u32)strlen(json), &out);
    CHECKF(ok && out.data && out.count == strlen(want) && out.data[out.count] == 0 && !strcmp(out.data, want),
           "json_to_toon(%s)\n  got:  [%s]\n  want: [%s]", json, ok && out.data ? out.data : "(false)", want);
    vec_free(&out);
}

}  // namespace

TEST(test_json2toon_tabular, "json2toon: tabular arrays of uniform objects and savings") {
    check_toon(
        R"([{"id":1,"name":"Alice","active":true},{"id":2,"name":"Bob","active":false},{"id":3,"name":"Carol","active":null}])",
        "[3]{id,name,active}:\n"
        "  1,Alice,true\n"
        "  2,Bob,false\n"
        "  3,Carol,null");

    check_toon(
        R"({"users":[{"id":1,"role":"admin"},{"id":2,"role":"dev"}]})",
        "users[2]{id,role}:\n"
        "  1,admin\n"
        "  2,dev");

    // 20-row uniform dataset: verify >30% savings vs minified JSON through the savings gate.
    Vec<char> big = {};
    buf_append(&big, "{\"users\":[", 10);
    for (u32 i = 0; i < 20; ++i) {
        if (i) buf_append(&big, ",", 1);
        buf_printf(&big, "{\"id\":%u,\"name\":\"user_%u\",\"role\":\"engineer\",\"score\":95.5,\"active\":%s}",
                   i + 1, i + 1, (i % 2) ? "false" : "true");
    }
    buf_append(&big, "]}", 2);

    Vec<char> out = {};
    CHECK(json_to_toon_if_smaller(big.data, big.count, &out));
    CHECKF(out.data && out.data[out.count] == 0 && strlen(out.data) == out.count, "NUL-termination mismatch");
    CHECKF(strstr(out.data, "users[20]{id,name,role,score,active}:\n  1,user_1,engineer,95.5,true") != nullptr,
           "unexpected TOON:\n%.300s", out.data);
    CHECKF((u64)out.count * 100 < (u64)big.count * 70, "expected >30%% savings: %u vs %u", out.count, big.count);
    vec_free(&out);
    vec_free(&big);
}

TEST(test_json2toon_structures, "json2toon: nested objects, inline primitive arrays, mixed arrays, empties") {
    check_toon("{}", "{}");
    check_toon("[]", "[]");
    check_toon("null", "null");
    check_toon("true", "true");
    check_toon("42", "42");
    check_toon("\"hello\"", "hello");
    check_toon("\"true\"", "\"true\"");

    check_toon(
        R"({"empty_obj":{},"empty_arr":[],"nums":[1,2,3],"nested":{"a":"hi","b":42}})",
        "empty_obj: {}\n"
        "empty_arr[0]:\n"
        "nums[3]: 1,2,3\n"
        "nested:\n"
        "  a: hi\n"
        "  b: 42");

    check_toon(
        R"([10, 20, "x", true, null])",
        "[5]: 10,20,x,true,null");

    check_toon(
        R"([1, {"a": 2, "b": [3, 4]}, ["p", "q"], {}, []])",
        "[5]:\n"
        "  - 1\n"
        "  - a: 2\n"
        "    b[2]: 3,4\n"
        "  - [2]: p,q\n"
        "  - {}\n"
        "  - []");

    // Different key order -> not tabular.
    check_toon(
        R"([{"a":1,"b":2},{"b":3,"a":4}])",
        "[2]:\n"
        "  - a: 1\n"
        "    b: 2\n"
        "  - b: 3\n"
        "    a: 4");

    // Single-element array of objects -> list item, not tabular.
    check_toon(
        R"([{"a":1,"b":2}])",
        "[1]:\n"
        "  - a: 1\n"
        "    b: 2");

    // Array of empty objects -> not tabular.
    check_toon(
        R"([{},{}])",
        "[2]:\n"
        "  - {}\n"
        "  - {}");

    // List-item object whose first field is a nested object.
    check_toon(
        R"({"items":[{"meta":{"x":1},"name":"ok"}]})",
        "items[1]:\n"
        "  - meta:\n"
        "      x: 1\n"
        "    name: ok");
}

TEST(test_json2toon_quoting, "json2toon: string/key quoting edge cases, numbers, UTF-8") {
    check_toon(
        R"({"comma":"a,b","colon":"a:b","lead":" x","trail":"x ","mid":"a b","empty":""})",
        "comma: \"a,b\"\n"
        "colon: \"a:b\"\n"
        "lead: \" x\"\n"
        "trail: \"x \"\n"
        "mid: a b\n"
        "empty: \"\"");

    check_toon(
        R"({"t":"true","f":"false","n":"null","num":"123","zero":"0","flt":"3.14","exp":"1e5","lz":"007","date":"2026-07-28"})",
        "t: \"true\"\n"
        "f: \"false\"\n"
        "n: \"null\"\n"
        "num: \"123\"\n"
        "zero: \"0\"\n"
        "flt: \"3.14\"\n"
        "exp: \"1e5\"\n"
        "lz: \"007\"\n"
        "date: 2026-07-28");

    check_toon(
        R"({"dash":"-x","only":"-","inner":"a-b","nl":"a\nb","tab":"a\tb","q":"a\"b","bs":"a\\b","br":"[1]","bc":"{x}"})",
        "dash: \"-x\"\n"
        "only: \"-\"\n"
        "inner: a-b\n"
        "nl: \"a\\nb\"\n"
        "tab: \"a\\tb\"\n"
        "q: \"a\\\"b\"\n"
        "bs: \"a\\\\b\"\n"
        "br: \"[1]\"\n"
        "bc: \"{x}\"");

    // UTF-8 stays unquoted.
    check_toon(
        "{\"u\":\"caf\xC3\xA9 \xE4\xB8\x96\xE7\x95\x8C\"}",
        "u: caf\xC3\xA9 \xE4\xB8\x96\xE7\x95\x8C");

    // Special keys are quoted; identifier/dotted keys are unquoted.
    check_toon(
        R"({"x-mcp-header":"v","with space":1,"normal_key.1":2,"":3})",
        "\"x-mcp-header\": v\n"
        "\"with space\": 1\n"
        "normal_key.1: 2\n"
        "\"\": 3");

    // Numbers preserve exact JSON source text (including > 2^53 integers and exponents).
    check_toon(
        R"({"big":9007199254740993,"exp":1e+20,"neg":-0.005})",
        "big: 9007199254740993\n"
        "exp: 1e+20\n"
        "neg: -0.005");
}

TEST(test_json2toon_gate_and_safety, "json2toon: savings gate, pretty fallback, short/non-JSON/malformed/deep") {
    // Pretty-printed non-tabular JSON (single long quoted string with colons/commas) -> falls back to minified JSON.
    Vec<char> pretty = {};
    buf_append(&pretty, "{\n    \"payload\": \"", 18);
    for (u32 i = 0; i < 35; ++i) buf_append(&pretty, "key:val,", 8);
    buf_append(&pretty, "\"\n}\n", 4);
    // Add extra whitespace so pretty-printed is clearly larger than minified.
    Vec<char> padded = {};
    buf_append(&padded, "          \n          ", 21);
    buf_append(&padded, pretty.data, pretty.count);
    buf_append(&padded, "          \n", 11);

    Vec<char> out = {};
    CHECK(json_to_toon_if_smaller(padded.data, padded.count, &out));
    CHECKF(out.data && out.data[0] == '{' && !strchr(out.data, '\n') && out.count >= 256 && out.count < padded.count,
           "expected minified JSON fallback, got (%u B): %.120s", out.count, out.data ? out.data : "(null)");
    // Running the gate again on already-minified non-tabular JSON (>= 256 B) returns false (TOON doesn't save >= 15%).
    Vec<char> out2 = {};
    CHECK(!json_to_toon_if_smaller(out.data, out.count, &out2));
    CHECK(out2.count == 0);
    vec_free(&out);
    vec_free(&out2);
    vec_free(&pretty);
    vec_free(&padded);

    // Short JSON (< 256 bytes default) is left untouched; smaller min_bytes allows conversion.
    const char* small_tab = R"([{"id":1,"name":"alice","role":"dev"},{"id":2,"name":"bob","role":"ops"},{"id":3,"name":"carol","role":"qa"}])";
    CHECK(strlen(small_tab) < 256);
    CHECK(!json_to_toon_if_smaller(small_tab, (u32)strlen(small_tab), &out));
    CHECK(json_to_toon_if_smaller(small_tab, (u32)strlen(small_tab), &out, 64));
    CHECK(out.data && strstr(out.data, "[3]{id,name,role}:") != nullptr && out.count < strlen(small_tab));
    vec_free(&out);

    // Non-JSON text >= 256 bytes.
    Vec<char> prose = {};
    buf_append(&prose, "[INFO] ", 7);
    for (u32 i = 0; i < 40; ++i) buf_append(&prose, "plain log text ", 15);
    CHECK(!json_to_toon_if_smaller(prose.data, prose.count, &out));
    prose.count = 0;
    buf_append(&prose, "<html><body>", 12);
    for (u32 i = 0; i < 40; ++i) buf_append(&prose, "<p>hello</p>", 12);
    buf_append(&prose, "</body></html>", 14);
    CHECK(!json_to_toon_if_smaller(prose.data, prose.count, &out));
    vec_free(&prose);

    // Malformed JSON >= 256 bytes.
    Vec<char> bad = {};
    buf_append(&bad, "{\"items\":[", 10);
    for (u32 i = 0; i < 20; ++i) buf_append(&bad, "{\"a\":1},", 8);
    buf_append(&bad, "{\"a\":2}]} trailing", 18);
    CHECK(!json_to_toon(bad.data, bad.count, &out));
    CHECK(!json_to_toon_if_smaller(bad.data, bad.count, &out));
    vec_free(&bad);

    // Null / empty inputs.
    CHECK(!json_to_toon(nullptr, 0, &out));
    CHECK(!json_to_toon("", 0, &out));
    CHECK(!json_to_toon("{}", 2, nullptr));
    CHECK(!json_to_toon_if_smaller(nullptr, 500, &out));

    // Deeply nested JSON (DoS safety: bounded, no stack overflow).
    Vec<char> deep_arr = {}, deep_obj = {};
    for (u32 i = 0; i < 300; ++i) buf_append(&deep_arr, "[", 1);
    for (u32 i = 0; i < 300; ++i) buf_append(&deep_arr, "]", 1);
    CHECK(!json_to_toon(deep_arr.data, deep_arr.count, &out));
    CHECK(!json_to_toon_if_smaller(deep_arr.data, deep_arr.count, &out));
    for (u32 i = 0; i < 300; ++i) buf_append(&deep_obj, "{\"a\":", 5);
    buf_append(&deep_obj, "1", 1);
    for (u32 i = 0; i < 300; ++i) buf_append(&deep_obj, "}", 1);
    CHECK(!json_to_toon(deep_obj.data, deep_obj.count, &out));
    CHECK(!json_to_toon_if_smaller(deep_obj.data, deep_obj.count, &out));
    vec_free(&deep_arr);
    vec_free(&deep_obj);

    // Aliasing: out == input buffer works safely.
    Vec<char> alias = {};
    buf_append(&alias, "[", 1);
    for (u32 i = 0; i < 12; ++i) {
        if (i) buf_append(&alias, ",", 1);
        buf_printf(&alias, "{\"id\":%u,\"name\":\"item_%u\",\"status\":\"ok\"}", i, i);
    }
    buf_append(&alias, "]", 1);
    const u32 orig_len = alias.count;
    CHECK(json_to_toon_if_smaller(alias.data, alias.count, &alias));
    CHECK(alias.count < orig_len && strstr(alias.data, "[12]{id,name,status}:") != nullptr);
    vec_free(&alias);
    vec_free(&out);
}
