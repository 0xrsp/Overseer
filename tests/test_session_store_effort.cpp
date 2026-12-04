// Msg.effort in the session JSONL (project/session_store.h): written as "effort" for recorded levels, read back,
// absent in older files → EFF_DEFAULT.
#include "core/str.h"
#include "llm/ids.h"
#include "project/session_store.h"
#include "test.h"
#include <string.h>

TEST(test_session_store_effort, "session store: message effort round trip; old lines without it load as default") {
    Transcript t = {};
    const u32 a = tr_add_msg(&t, ROLE_ASSISTANT, PROV_HARNESS, 4, "opus");
    tr_add_text(&t, a, "hi");
    CHECK(t.msgs.data[a].effort == EFF_DEFAULT);        // new messages: not recorded
    t.msgs.data[a].effort = EFF_XHIGH;
    const u32 b = tr_add_msg(&t, ROLE_ASSISTANT, PROV_ANTHROPIC, 4, "claude-opus-5-5");
    tr_add_text(&t, b, "there");
    Vec<char> line = {};
    session_write_msg(&line, &t, a);
    vec_push(&line, '\0');
    CHECKF(strstr(line.data, "\"effort\":\"xhigh\""), "%s", line.data);
    Transcript back = {};
    CHECK(session_parse_msg(&back, line.data, line.count - 1));
    CHECK(back.msgs.count == 1 && back.msgs.data[0].effort == EFF_XHIGH && back.msgs.data[0].provider == PROV_HARNESS);
    line.count = 0;
    session_write_msg(&line, &t, b);
    vec_push(&line, '\0');
    CHECK(!strstr(line.data, "\"effort\""));          // default isn't written
    CHECK(session_parse_msg(&back, line.data, line.count - 1) && back.msgs.data[1].effort == EFF_DEFAULT);
    // A line from before the field, and one with a level from a newer version.
    const char* old = R"({"role":"assistant","provider":"anthropic","account":4,"model":"m","time":1,"stop":"end","parts":[{"kind":"text","text":"x"}]})";
    CHECK(session_parse_msg(&back, old, (u32)strlen(old)) && back.msgs.data[2].effort == EFF_DEFAULT);
    const char* future = R"({"role":"assistant","provider":"anthropic","effort":"ultra","parts":[]})";
    CHECK(session_parse_msg(&back, future, (u32)strlen(future)) && back.msgs.data[3].effort == EFF_DEFAULT);
    const char* low = R"({"role":"assistant","provider":"openai","effort":"low","parts":[]})";
    CHECK(session_parse_msg(&back, low, (u32)strlen(low)) && back.msgs.data[4].effort == EFF_LOW);
    vec_free(&line);
    tr_free(&t);
    tr_free(&back);
}
