#include "core/json.h"
#include "llm/models.h"
#include "llm/stream.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

TEST(test_transcript_basic, "llm: transcript messages, parts, truncate") {
    Transcript t = {};
    const u32 u = tr_add_msg(&t, ROLE_USER);
    CHECK(tr_add_text(&t, u, "hello"));
    const u32 a = tr_add_msg(&t, ROLE_ASSISTANT, PROV_ANTHROPIC, 7, "claude-opus-5-5");
    CHECK(tr_add_tool_call(&t, a, "call_1", "read", "{\"path\":\"a.txt\"}"));
    CHECK(!tr_add_text(&t, u, "not last"));              // only the last message takes parts
    const u32 r = tr_add_msg(&t, ROLE_USER);
    CHECK(tr_add_tool_result(&t, r, "call_1", "contents", 8, false));
    CHECK(t.msgs.count == 3 && t.parts.count == 3);
    CHECK(!strcmp(tr_s(&t, tr_part(&t, a, 0)->args), "{\"path\":\"a.txt\"}"));
    CHECK(!strcmp(tr_s(&t, t.msgs.data[a].model), "claude-opus-5-5"));
    tr_truncate(&t, 1);
    CHECK(t.msgs.count == 1 && t.parts.count == 1);
    tr_free(&t);
}

TEST(test_stream_accum, "llm: stream accumulator commits interleaved blocks") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    accum_init(acc);
    StreamSink sink = accum_sink(acc);
    auto ev = [&](u8 kind, u32 index, const char* text = nullptr, u8 part = 0, const char* id = nullptr, const char* name = nullptr) {
        StreamEvent e = {};
        e.kind = kind;
        e.index = index;
        e.text = text;
        e.len = text ? (u32)strlen(text) : 0;
        e.part_kind = part;
        e.id = id;
        e.name = name;
        sink_emit(&sink, &e);
    };
    ev(SEV_START, 0, "model-x");
    ev(SEV_BLOCK_START, 0, nullptr, PART_THINKING);
    ev(SEV_DELTA, 0, "hmm ");
    ev(SEV_BLOCK_START, 1, nullptr, PART_TOOL_CALL, "c1", "grep");
    ev(SEV_DELTA, 0, "ok");
    ev(SEV_OPAQUE, 0, "sig");
    ev(SEV_DELTA, 1, "{\"q\":");
    ev(SEV_DELTA, 1, "1}");
    ev(SEV_BLOCK_STOP, 0);
    StreamEvent stop = {};
    stop.kind = SEV_STOP;
    stop.stop = STOP_TOOL_USE;
    sink_emit(&sink, &stop);
    Transcript t = {};
    const u32 m = accum_commit(acc, &t, PROV_ANTHROPIC, 3);
    CHECK(m == 0 && t.msgs.data[0].part_count == 2 && t.msgs.data[0].stop == STOP_TOOL_USE);
    const Part* th = tr_part(&t, 0, 0);
    const Part* tc = tr_part(&t, 0, 1);
    CHECK(th->kind == PART_THINKING && !strcmp(tr_s(&t, th->text), "hmm ok") && !strcmp(tr_s(&t, th->opaque), "sig"));
    CHECK(tc->kind == PART_TOOL_CALL && !strcmp(tr_s(&t, tc->args), "{\"q\":1}") && !strcmp(tr_s(&t, tc->name), "grep"));
    CHECK((tc->flags & PF_PARTIAL) && !(th->flags & PF_PARTIAL));   // block 1 never got BLOCK_STOP
    tr_free(&t);
    accum_free(acc);
    free(acc);
}

TEST(test_model_effort, "llm: model effort snapping and unknown-model caps") {
    ModelCaps m = {};
    m.effort_mask = effort_bit(EFF_LOW) | effort_bit(EFF_HIGH);
    CHECK(model_effort(&m, EFF_LOW) == EFF_LOW);
    CHECK(model_effort(&m, EFF_MEDIUM) == EFF_HIGH);
    CHECK(model_effort(&m, EFF_MAX) == EFF_HIGH);
    CHECK(model_effort(&m, EFF_DEFAULT) == EFF_DEFAULT);
    ModelCaps scratch;
    const ModelCaps* u = model_caps(PROV_OPENAI, "some-future-model", &scratch);
    CHECK(u == &scratch && (u->flags & MF_FROM_API) && u->effort_kind == EK_OPENAI);
}

TEST(test_json_roundtrip, "core: JSON parse + write") {
    JsonDoc d = {};
    const char* src = "{\"a\":[1,2,{\"b\":\"x\\u00e9\\n\"}],\"c\":true}";
    CHECK(json_parse(&d, src, (u32)strlen(src)));
    const u32 a = json_get(&d, 0, "a");
    CHECK(json_kind(&d, a) == JSON_ARRAY && json_node(&d, a)->count == 3);
    Vec<char> out = {};
    JsonWriter w;
    jw_init(&w, &out);
    jw_obj_begin(&w);
    jw_key(&w, "s");
    jw_str(&w, "q\"\n");
    jw_obj_end(&w);
    vec_push(&out, (char)0);
    CHECK(!strcmp(out.data, "{\"s\":\"q\\\"\\n\"}"));
    vec_free(&out);
    json_free(&d);
}
