// Pull request CI in the agent loop (agent/prwatch.h): a turn whose shell call opened a pull request starts a watch,
// ade-fake-gh answers the polls, and the finished CI wakes the idle agent with a report in a turn of its own.
#include "test_loop.h"
#include "test.h"
#include <windows.h>
#include <string.h>

const char* test_fake_exe(const char* name, char* buf, u32 cap);   // test_mcp_stdio.cpp

namespace {

const char FAILED[] =
    "{\"state\":\"OPEN\",\"headRefOid\":\"abc1234def\",\"statusCheckRollup\":[{\"__typename\":\"CheckRun\",\"name\":\"test\","
    "\"workflowName\":\"CI\",\"status\":\"COMPLETED\",\"conclusion\":\"FAILURE\",\"detailsUrl\":\"https://github.com/acme/widgets/actions/runs/9\"}]}";

bool wait_requests(LoopEnv* e, u32 n, u32 ms) {
    for (u32 t = 0; t < ms; t += 10) {
        if (lsrv_requests(e->srv) >= n) return true;
        Sleep(10);
    }
    return false;
}

}  // namespace

TEST(test_loop_pr_ci, "loop: a pull request the agent opened is watched and its CI result wakes the agent") {
    char gh[1024];
    // The first poll waits 2 s: time for the user's auto-fix pick before the result.
    prwatch_set_gh(test_fake_exe("ade-fake-gh.exe", gh, sizeof(gh)), 2000);
    SetEnvironmentVariableA("ADE_FAKE_GH_OUT", FAILED);
    LoopEnv e;
    CHECK(lenv_init(&e, "prci"));
    e.ctx.watch_ci = true;
    Vec<char> sse = {}, body = {};
    sse_call(&sse, "toolu_pr", "shell", R"({"command":"echo gh pr create: https://github.com/acme/widgets/pull/7"})");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "Opened pull request #7.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "The test job fails: fixing it.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    SessionSettings st = e.st;
    st.mode = PERM_FULL;
    AgentSession* s = sess_create(LOOP_PROJECT, &st);
    CHECK(s);
    PrWatch w[PRWATCH_MAX];
    if (s) {
        CHECK(sess_send(s, "Open a pull request", nullptr, 0, &e.ctx));
        CHECK(lwait_done(s));
        CHECKF(lsrv_requests(e.srv) == 2, "%u requests", lsrv_requests(e.srv));
        CHECK(sess_pr_list(s, w, PRWATCH_MAX, nullptr) == 1);
        CHECK(w[0].ref.number == 7 && !strcmp(w[0].ref.url, "https://github.com/acme/widgets/pull/7") && w[0].fix == PRFIX_UNSET);
        CHECK(sess_pr_set_fix(s, w[0].id, PRFIX_AUTO));
        // The poll finds the failed check: a turn of its own tells the agent to fix it.
        CHECK(wait_requests(&e, 3, 15000));
        CHECK(lwait_done(s));
        CHECK(lsrv_request(e.srv, 2, nullptr, &body));
        CHECK(lcontains(&body, "[CI update from the app") && lcontains(&body, "1 of 1 checks failed"));
        CHECK(lcontains(&body, "CI / test") && lcontains(&body, "automatic fix round 1 of 3"));
        CHECK(sess_pr_list(s, w, PRWATCH_MAX, nullptr) == 1 && w[0].phase == PRP_FAILED && !w[0].report_due);
        // The same commit polled again: nothing new to tell.
        Sleep(300);
        CHECK(lsrv_requests(e.srv) == 3);
        CHECK(sess_pr_remove(s, w[0].id) && sess_pr_list(s, w, PRWATCH_MAX, nullptr) == 0);
        sess_close(s);
    }
    prwatch_set_gh(nullptr);
    SetEnvironmentVariableA("ADE_FAKE_GH_OUT", nullptr);
    vec_free(&sse);
    vec_free(&body);
    lenv_free(&e);
}

TEST(test_loop_pr_ci_off, "loop: no watch when the setting is off") {
    LoopEnv e;
    CHECK(lenv_init(&e, "prcioff"));
    Vec<char> sse = {};
    sse_call(&sse, "toolu_pr", "shell", R"({"command":"echo gh pr create: https://github.com/acme/widgets/pull/8"})");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "Opened it.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    SessionSettings st = e.st;
    st.mode = PERM_FULL;
    AgentSession* s = sess_create(LOOP_PROJECT, &st);
    CHECK(s);
    if (s) {
        CHECK(sess_send(s, "Open a pull request", nullptr, 0, &e.ctx));
        CHECK(lwait_done(s));
        PrWatch w[PRWATCH_MAX];
        CHECK(sess_pr_list(s, w, PRWATCH_MAX, nullptr) == 0);
        sess_close(s);
    }
    vec_free(&sse);
    lenv_free(&e);
}

TEST(test_loop_pr_watch_cmd, "loop: /watch on a session without a turn yet; its CI result starts one") {
    char gh[1024];
    prwatch_set_gh(test_fake_exe("ade-fake-gh.exe", gh, sizeof(gh)), 200);
    SetEnvironmentVariableA("ADE_FAKE_GH_OUT", "{\"url\":\"https://github.com/acme/widgets/pull/21\",\"state\":\"OPEN\","
                                               "\"headRefOid\":\"c0ffee\",\"statusCheckRollup\":[{\"__typename\":\"StatusContext\","
                                               "\"context\":\"ci\",\"state\":\"SUCCESS\"}]}");
    LoopEnv e;
    CHECK(lenv_init(&e, "prwatchcmd"));
    Vec<char> sse = {}, body = {};
    sse_answer(&sse, "CI passed on #21. Merge it?");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (s) {
        PrRef ref;
        CHECK(prwatch_parse_target("#21", &ref));
        CHECK(sess_pr_watch(s, &ref, &e.ctx));      // e.ctx.watch_ci is off: an explicit watch still runs
        CHECK(!sess_pr_watch(s, &ref, &e.ctx));     // the same number twice
        CHECK(wait_requests(&e, 1, 15000));
        CHECK(lwait_done(s));
        CHECK(lsrv_request(e.srv, 0, nullptr, &body));
        CHECK(lcontains(&body, "Pull request #21 (acme/widgets): its check passed") && lcontains(&body, "check out its branch"));
        PrWatch w[PRWATCH_MAX];
        CHECK(sess_pr_list(s, w, PRWATCH_MAX, nullptr) == 1 && w[0].phase == PRP_PASSED && w[0].by_user);
        CHECK(!strcmp(w[0].ref.url, "https://github.com/acme/widgets/pull/21"));
        CHECK(lmsg_count(s) == 2);
        sess_close(s);
    }
    prwatch_set_gh(nullptr);
    SetEnvironmentVariableA("ADE_FAKE_GH_OUT", nullptr);
    vec_free(&sse);
    vec_free(&body);
    lenv_free(&e);
}

TEST(test_loop_pr_review_cmd, "loop: /review runs a review turn and watches its PR's CI once the turn finishes") {
    char gh[1024];
    prwatch_set_gh(test_fake_exe("ade-fake-gh.exe", gh, sizeof(gh)), 200);
    SetEnvironmentVariableA("ADE_FAKE_GH_OUT", "{\"url\":\"https://github.com/acme/widgets/pull/22\",\"state\":\"OPEN\","
                                               "\"headRefOid\":\"deadbeef\",\"statusCheckRollup\":[{\"__typename\":\"StatusContext\","
                                               "\"context\":\"ci\",\"state\":\"SUCCESS\"}]}");
    LoopEnv e;
    CHECK(lenv_init(&e, "prreviewcmd"));
    Vec<char> sse = {}, body = {};
    sse_answer(&sse, "Reviewed #22 and pushed fixes.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "CI passed on #22. Merge it?");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (s) {
        PrRef ref;
        CHECK(prwatch_parse_review("pr #22 check security", &ref, nullptr, 0));
        CHECK(sess_pr_review(s, &ref, "check security", &e.ctx));
        // Request 0: the review turn; once it finishes, PR #22 is watched and request 1 gets the CI result.
        CHECK(wait_requests(&e, 2, 15000));
        CHECK(lwait_done(s));
        CHECK(lsrv_request(e.srv, 0, nullptr, &body));
        CHECK(lcontains(&body, "Review pull request #22 of this repository and fix all findings."));
        CHECK(lcontains(&body, "Focus: check security"));
        CHECK(lsrv_request(e.srv, 1, nullptr, &body));
        CHECK(lcontains(&body, "[CI update from the app") && lcontains(&body, "Pull request #22 (acme/widgets): its check passed"));
        PrWatch w[PRWATCH_MAX];
        CHECK(sess_pr_list(s, w, PRWATCH_MAX, nullptr) == 1 && w[0].phase == PRP_PASSED && w[0].by_user);
        CHECK(!strcmp(w[0].ref.url, "https://github.com/acme/widgets/pull/22"));
        sess_close(s);
    }
    prwatch_set_gh(nullptr);
    SetEnvironmentVariableA("ADE_FAKE_GH_OUT", nullptr);
    vec_free(&sse);
    vec_free(&body);
    lenv_free(&e);
}
