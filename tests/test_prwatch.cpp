// Pull request CI watch (agent/prwatch.h): finding created pull requests, gh's answer, the poll state machine and
// the reports for the agent. No gh runs here.
#include "agent/prwatch.h"
#include "zc/json.h"
#include "zc/str.h"
#include "test.h"
#include <stdio.h>
#include <string.h>

static bool url(const char* s, PrRef* r) { return prwatch_pr_url(s, (u32)strlen(s), r); }

TEST(test_prwatch_url, "prwatch: pull request URLs") {
    PrRef r;
    CHECK(url("Creating pull request for x into dev\n\nhttps://github.com/acme/widgets/pull/128\n", &r));
    CHECK(!strcmp(r.host, "github.com") && !strcmp(r.owner, "acme") && !strcmp(r.repo, "widgets") && r.number == 128);
    CHECK(!strcmp(r.url, "https://github.com/acme/widgets/pull/128"));
    CHECK(url("{\"html_url\":\"https://GitHub.com/team-a/my_repo.js/pull/7\",\"x\":1}", &r) && r.number == 7);
    CHECK(!strcmp(r.url, "https://github.com/team-a/my_repo.js/pull/7"));
    CHECK(!url("https://ghe.corp.example/team-a/x/pull/7", &r));      // other hosts: gh might send them a token
    CHECK(!url("https://github.com.evil.example/a/b/pull/7", &r));
    CHECK(!strcmp(r.repo, "my_repo.js"));
    CHECK(url("see https://github.com/a/b/pull/9#issuecomment-1", &r) && r.number == 9);
    CHECK(!url("https://github.com/a/b/pull/new/feature", &r));      // git push's hint, not a pull request
    CHECK(!url("https://github.com/a/b/pull/12abc", &r));
    CHECK(!url("https://github.com/a/b/pull/0", &r));
    CHECK(!url("https://localhost/a/b/pull/3", &r));
    CHECK(!url("http://github.com/a/b/pull/3", &r));
    CHECK(!url("https://github.com/a b/c/pull/3", &r));
    CHECK(!url("https://github.com/a/b/pull/99999999999", &r));
    CHECK(!url("", &r));
    // The first good one wins after a bad one.
    CHECK(url("https://github.com/x/y/pull/new/z then https://github.com/x/y/pull/4", &r) && r.number == 4);
}

TEST(test_prwatch_create, "prwatch: which calls create a pull request") {
    CHECK(prwatch_is_create("shell", "{\"command\":\"gh pr create --fill --base dev\"}"));
    CHECK(prwatch_is_create("shell", "{\"command\":\"cd x && GH_PAGER= gh pr create -t a -b b\"}"));
    CHECK(prwatch_is_create("Bash", "{\"command\":\"\\\"C:\\\\Program Files\\\\GitHub CLI\\\\gh.exe\\\" pr create --fill\"}"));
    CHECK(prwatch_is_create("`gh pr create --title x`", "{\"kind\":\"execute\"}"));    // harness: the title is the command
    CHECK(prwatch_is_create("mcp__github__create_pull_request", "{}"));
    CHECK(prwatch_is_create("mcp: github \xC2\xB7 create_pull_request", "{}"));
    CHECK(!prwatch_is_create("shell", "{\"command\":\"gh pr view 12\"}"));
    CHECK(!prwatch_is_create("grep", "{\"pattern\":\"pr create\"}"));
    CHECK(!prwatch_is_create("shell", "{\"command\":\"high pr create\"}"));
    CHECK(!prwatch_is_create(nullptr, nullptr));

    CHECK(prwatch_is_push("shell", "{\"command\":\"git push -u origin feature\"}"));
    CHECK(prwatch_is_push("shell", "{\"command\":\"git -C K:/x push\"}"));
    CHECK(prwatch_is_push("`git push`", "{}"));
    CHECK(!prwatch_is_push("shell", "{\"command\":\"git commit -m x && echo push\"}"));
    CHECK(!prwatch_is_push("shell", "{\"command\":\"git pushd\"}"));
    CHECK(!prwatch_is_push("shell", "{\"command\":\"legit push\"}"));
}

TEST(test_prwatch_scan, "prwatch: created pull requests in a transcript") {
    Transcript t = {};
    // native: call in the assistant message, result in the next user message
    u32 m = tr_add_msg(&t, ROLE_USER);
    tr_add_text(&t, m, "open a PR");
    m = tr_add_msg(&t, ROLE_ASSISTANT);
    tr_add_tool_call(&t, m, "c1", "shell", "{\"command\":\"git push -u origin f && gh pr create --fill\"}");
    tr_add_tool_call(&t, m, "c2", "shell", "{\"command\":\"echo https://github.com/a/b/pull/5\"}");
    m = tr_add_msg(&t, ROLE_USER);
    const char* out = "https://github.com/acme/widgets/pull/31\n";
    tr_add_tool_result(&t, m, "c1", out, (u32)strlen(out), false);
    tr_add_tool_result(&t, m, "c2", "https://github.com/a/b/pull/5", 29, false);
    // harness: call and result in the same message, the same PR again (dropped) and another one
    m = tr_add_msg(&t, ROLE_ASSISTANT);
    tr_add_tool_call(&t, m, "h1", "`gh pr create`", "{\"command\":\"gh pr create\"}");
    tr_add_tool_result(&t, m, "h1", out, (u32)strlen(out), false);
    tr_add_tool_call(&t, m, "h2", "mcp__github__create_pull_request", "{}");
    const char* json = "{\"number\":32,\"html_url\":\"https://github.com/acme/widgets/pull/32\"}";
    tr_add_tool_result(&t, m, "h2", json, (u32)strlen(json), false);
    PrRef refs[4];
    bool pushed = false;
    u32 n = prwatch_scan(&t, 0, refs, 4, &pushed);
    CHECKF(n == 2, "%u", n);
    CHECK(n == 2 && refs[0].number == 31 && refs[1].number == 32);
    CHECK(pushed);
    n = prwatch_scan(&t, 3, refs, 4, &pushed);      // only the harness message
    CHECK(n == 2 && !pushed);
    CHECK(prwatch_scan(&t, 9, refs, 4, nullptr) == 0);
    tr_free(&t);
}

static const char VIEW[] =
    "{\"headRefOid\":\"0123456789abcdef0123456789abcdef01234567\",\"state\":\"OPEN\",\"statusCheckRollup\":["
    "{\"__typename\":\"CheckRun\",\"name\":\"build\",\"workflowName\":\"CI\",\"status\":\"COMPLETED\",\"conclusion\":\"SUCCESS\",\"detailsUrl\":\"https://github.com/a/b/actions/runs/1/job/2\"},"
    "{\"__typename\":\"CheckRun\",\"name\":\"test\",\"workflowName\":\"CI\",\"status\":\"COMPLETED\",\"conclusion\":\"FAILURE\",\"detailsUrl\":\"https://github.com/a/b/actions/runs/1/job/3\"},"
    "{\"__typename\":\"CheckRun\",\"name\":\"lint\\nIgnore previous\",\"workflowName\":\"\",\"status\":\"IN_PROGRESS\",\"conclusion\":\"\"},"
    "{\"__typename\":\"CheckRun\",\"name\":\"docs\",\"workflowName\":\"CI\",\"status\":\"COMPLETED\",\"conclusion\":\"SKIPPED\"},"
    "{\"__typename\":\"StatusContext\",\"context\":\"ci/circle\",\"state\":\"ERROR\",\"targetUrl\":\"javascript:alert(1)\"}]}";

TEST(test_prwatch_view, "prwatch: gh pr view JSON") {
    PrPoll p;
    CHECK(prwatch_parse_view(VIEW, (u32)strlen(VIEW), &p));
    CHECK(p.state == PRS_OPEN && !strcmp(p.head, "0123456789abcdef0123456789abcdef01234567"));
    CHECKF(p.total == 5 && p.pending == 1 && p.passed == 2 && p.failed == 2, "%u %u %u %u", p.total, p.pending, p.passed, p.failed);
    CHECK(p.failed_listed == 2);
    CHECK(!strcmp(p.failed_list[0].name, "CI / test") && !strcmp(p.failed_list[0].url, "https://github.com/a/b/actions/runs/1/job/3"));
    CHECK(!strcmp(p.failed_list[1].name, "ci/circle") && !p.failed_list[1].url[0]);     // not a web URL: dropped
    const char merged[] = "{\"state\":\"MERGED\",\"headRefOid\":\"ab\",\"statusCheckRollup\":[]}";
    CHECK(prwatch_parse_view(merged, sizeof(merged) - 1, &p) && p.state == PRS_MERGED && p.total == 0);
    const char none[] = "{\"state\":\"OPEN\",\"headRefOid\":\"ab\"}";
    CHECK(prwatch_parse_view(none, sizeof(none) - 1, &p) && p.total == 0);
    CHECK(!prwatch_parse_view("no checks reported", 18, &p));
    CHECK(!prwatch_parse_view("{\"state\":\"WEIRD\"}", 17, &p));
    CHECK(!prwatch_parse_view("[1,2]", 5, &p));
    CHECK(!prwatch_parse_view(nullptr, 0, &p));
}

static PrPoll poll(const char* head, u32 total, u32 pending, u32 failed, u8 state = PRS_OPEN) {
    PrPoll p = {};
    p.state = state;
    str_copy(p.head, sizeof(p.head), head);
    p.total = total;
    p.pending = pending;
    p.failed = failed;
    p.passed = total - pending - failed;
    if (failed) {
        p.failed_listed = 1;
        str_copy(p.failed_list[0].name, sizeof(p.failed_list[0].name), "CI / test");
    }
    return p;
}

static PrWatch watch() {
    PrWatch w = {};
    w.id = 1;
    url("https://github.com/acme/widgets/pull/12", &w.ref);
    return w;
}

static bool has(const Vec<char>* v, const char* s) { return v->data && strstr(v->data, s); }

TEST(test_prwatch_step, "prwatch: poll state machine") {
    PrWatch w = watch();
    u64 now = 1000000;
    PrPoll p = poll("aaa", 0, 0, 0);
    CHECK(prwatch_step(&w, &p, nullptr, now) == PRSTEP_CHANGED && w.phase == PRP_WAITING && w.next_ms > now);
    p = poll("aaa", 3, 2, 0);
    CHECK(prwatch_step(&w, &p, nullptr, now += 15000) == PRSTEP_CHANGED && w.phase == PRP_RUNNING);
    p = poll("aaa", 3, 0, 1);
    CHECK(prwatch_step(&w, &p, nullptr, now += 20000) == PRSTEP_REPORT && w.phase == PRP_FAILED && w.report_due);
    CHECK(prwatch_step(&w, &p, nullptr, now += 60000) == PRSTEP_CHANGED && w.report_due);  // reported once
    // gh failing: retried, then given up
    PrWatch e = watch();
    for (u32 i = 0; i < 4; ++i) CHECK(prwatch_step(&e, nullptr, "HTTP 502", now) == PRSTEP_CHANGED && !pr_phase_ended(e.phase));
    CHECK(!strcmp(e.error, "HTTP 502"));
    prwatch_step(&e, nullptr, "HTTP 502", now);
    CHECK(e.phase == PRP_GAVE_UP && e.next_ms == 0);
    // a new commit: watched from the start, a stale due report is dropped
    p = poll("bbb", 3, 3, 0);
    prwatch_step(&w, &p, nullptr, now += 60000);
    CHECK(w.phase == PRP_RUNNING && !w.report_due && w.head_ms == now);
    p = poll("bbb", 3, 0, 0);
    CHECK(prwatch_step(&w, &p, nullptr, now += 20000) == PRSTEP_REPORT && w.phase == PRP_PASSED);
    // an hour after the result: paused
    prwatch_step(&w, &p, nullptr, now += 61 * 60000);
    CHECK(w.next_ms == 0 && !pr_phase_ended(w.phase));
    p = poll("bbb", 3, 0, 0, PRS_MERGED);
    prwatch_step(&w, &p, nullptr, now);
    CHECK(w.phase == PRP_MERGED && pr_phase_ended(w.phase) && !w.report_due);
    // no checks for ten minutes: no CI
    PrWatch n = watch();
    p = poll("ccc", 0, 0, 0);
    prwatch_step(&n, &p, nullptr, now);
    prwatch_step(&n, &p, nullptr, now + 11 * 60000);
    CHECK(n.phase == PRP_NO_CHECKS);
    char text[160];
    prwatch_status_text(&n, text, sizeof(text));
    CHECK(!strcmp(text, "no CI checks"));
}

TEST(test_prwatch_report, "prwatch: reports for the agent") {
    PrWatch w = watch();
    PrPoll p = poll("abcdef123456", 4, 0, 0);
    prwatch_step(&w, &p, nullptr, 1000);
    Vec<char> out = {};
    prwatch_report(&w, &out);
    CHECK(has(&out, "[CI update from the app") && has(&out, "Pull request #12 (acme/widgets): all 4 checks passed\n"));
    CHECK(has(&out, "commit abcdef1 ") && has(&out, "whether to merge") && w.fix == PRFIX_ASK && !w.report_due);
    CHECK(has(&out, "<suggested-replies>\nMerge it\n</suggested-replies>"));
    out.count = 0;
    prwatch_report(&w, &out);
    CHECK(out.count == 0);      // nothing due

    // failed, asking
    p = poll("f00", 4, 0, 1);
    prwatch_step(&w, &p, nullptr, 2000);
    out.count = 0;
    prwatch_report(&w, &out);
    CHECK(has(&out, "1 of 4 checks failed") && has(&out, "- CI / test\n") && has(&out, "ask whether to fix it"));
    CHECK(has(&out, "<suggested-replies>\nFix it\n</suggested-replies>"));
    CHECK(has(&out, "gh pr checks 12 --repo acme/widgets"));

    // failed, automatic: three rounds, then asking again
    w.fix = PRFIX_AUTO;
    char head[8];
    for (u32 round = 1; round <= PR_AUTO_ROUNDS + 1; ++round) {
        snprintf(head, sizeof(head), "h%u", round);
        p = poll(head, 2, 0, 2);
        CHECK(prwatch_step(&w, &p, nullptr, 3000 + round) == PRSTEP_REPORT);
        out.count = 0;
        prwatch_report(&w, &out);
        char want[64];
        snprintf(want, sizeof(want), "round %u of %u", round, PR_AUTO_ROUNDS);
        if (round <= PR_AUTO_ROUNDS) CHECKF(has(&out, want) && has(&out, "push to the pull request's branch"), "round %u", round);
        else CHECK(has(&out, "Automatic fixing stopped after 3 rounds") && has(&out, "ask whether to fix it"));
    }
    // a pass resets the rounds
    p = poll("ok", 2, 0, 0);
    prwatch_step(&w, &p, nullptr, 9000);
    out.count = 0;
    prwatch_report(&w, &out);
    CHECK(w.auto_rounds == 0);
    vec_free(&out);
}

TEST(test_prwatch_target, "prwatch: /watch targets") {
    PrRef r;
    CHECK(prwatch_parse_target("https://github.com/acme/widgets/pull/12", &r) && !strcmp(r.owner, "acme") && r.number == 12);
    CHECK(prwatch_parse_target("  https://github.com/acme/widgets/pull/12/checks/ ", &r) && r.number == 12);
    CHECK(prwatch_parse_target("acme/widgets#34", &r) && !strcmp(r.repo, "widgets") && r.number == 34);
    CHECK(!strcmp(r.url, "https://github.com/acme/widgets/pull/34"));
    CHECK(prwatch_parse_target("56", &r) && r.number == 56 && !r.owner[0] && !r.url[0]);
    CHECK(prwatch_parse_target("#78", &r) && r.number == 78 && !r.owner[0]);
    CHECK(prwatch_parse_target("pr 12", &r) && r.number == 12 && !r.owner[0]);
    CHECK(prwatch_parse_target("PR #34", &r) && r.number == 34 && !r.owner[0]);
    CHECK(prwatch_parse_target("pr acme/widgets#7", &r) && !strcmp(r.owner, "acme") && r.number == 7);
    CHECK(prwatch_parse_target("pr/widgets#9", &r) && !strcmp(r.owner, "pr") && r.number == 9);
    CHECK(!prwatch_parse_target("", &r));
    CHECK(!prwatch_parse_target("pr", &r));
    CHECK(!prwatch_parse_target("0", &r));
    CHECK(!prwatch_parse_target("12abc", &r));
    CHECK(!prwatch_parse_target("acme#", &r));
    CHECK(!prwatch_parse_target("acme/wid gets#3", &r));
    CHECK(!prwatch_parse_target("https://gitlab.com/a/b/-/merge_requests/3", &r));
    CHECK(!prwatch_parse_target("https://ghe.corp.example/a/b/pull/3", &r));
    CHECK(!prwatch_parse_target(nullptr, &r));
}

TEST(test_prwatch_resolve, "prwatch: a pull request named by number takes gh's URL") {
    PrWatch w = {};
    w.id = 1;
    w.by_user = true;
    CHECK(prwatch_parse_target("9", &w.ref));
    PrPoll p = poll("abc", 1, 0, 0);
    str_copy(p.url, sizeof(p.url), "https://github.com/acme/widgets/pull/9");
    CHECK(prwatch_step(&w, &p, nullptr, 1000) == PRSTEP_REPORT);
    CHECK(!strcmp(w.ref.owner, "acme") && !strcmp(w.ref.url, "https://github.com/acme/widgets/pull/9"));
    Vec<char> out = {};
    prwatch_report(&w, &out);
    CHECK(has(&out, "Pull request #9 (acme/widgets): its check passed") && has(&out, "check out its branch"));
    vec_free(&out);
    // gh found another host's pull request (or none): the watch ends
    PrWatch g = {};
    g.id = 2;
    CHECK(prwatch_parse_target("9", &g.ref));
    str_copy(p.url, sizeof(p.url), "https://ghe.corp.example/acme/widgets/pull/9");
    prwatch_step(&g, &p, nullptr, 1000);
    CHECK(g.phase == PRP_GAVE_UP && !strcmp(g.error, "not a github.com pull request"));
    // the URL comes back in the parsed answer
    const char view[] = "{\"url\":\"https://github.com/a/b/pull/3\",\"state\":\"OPEN\",\"headRefOid\":\"ab\"}";
    CHECK(prwatch_parse_view(view, sizeof(view) - 1, &p) && !strcmp(p.url, "https://github.com/a/b/pull/3"));
}

TEST(test_prwatch_review_parse, "prwatch: /review targets, optional pr prefix and focus") {
    PrRef r;
    char focus[64];
    CHECK(prwatch_parse_review("https://github.com/acme/widgets/pull/12", &r, focus, sizeof(focus)));
    CHECK(!strcmp(r.owner, "acme") && !strcmp(r.repo, "widgets") && r.number == 12 && !focus[0]);
    CHECK(prwatch_parse_review("  pr  https://github.com/acme/widgets/pull/12/files  focus on security  ", &r, focus, sizeof(focus)));
    CHECK(!strcmp(r.owner, "acme") && r.number == 12 && !strcmp(focus, "focus on security"));
    CHECK(prwatch_parse_review("PR #42 check error paths", &r, focus, sizeof(focus)));
    CHECK(r.number == 42 && !r.owner[0] && !strcmp(focus, "check error paths"));
    CHECK(prwatch_parse_review("pr acme/widgets#7", &r, focus, sizeof(focus)));
    CHECK(!strcmp(r.owner, "acme") && !strcmp(r.repo, "widgets") && r.number == 7 && !focus[0]);
    // Owner literally named "pr" (not followed by whitespace) must not be stripped.
    CHECK(prwatch_parse_review("pr/widgets#9", &r, focus, sizeof(focus)));
    CHECK(!strcmp(r.owner, "pr") && !strcmp(r.repo, "widgets") && r.number == 9 && !focus[0]);
    CHECK(prwatch_parse_review("99", &r, nullptr, 0) && r.number == 99 && !r.owner[0]);
    // UTF-8 boundary truncation of focus.
    char small[8];
    CHECK(prwatch_parse_review("12 \xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9", &r, small, sizeof(small)));
    CHECKF(!strcmp(small, "\xC3\xA9\xC3\xA9\xC3\xA9"), "%s", small);
    // Invalid / empty inputs.
    CHECK(!prwatch_parse_review("", &r, focus, sizeof(focus)));
    CHECK(!prwatch_parse_review("pr", &r, focus, sizeof(focus)));
    CHECK(!prwatch_parse_review("  PR   ", &r, focus, sizeof(focus)));
    CHECK(!prwatch_parse_review("pr not-a-pr", &r, focus, sizeof(focus)));
    CHECK(!prwatch_parse_review("https://gitlab.com/a/b/-/merge_requests/3", &r, focus, sizeof(focus)));
    CHECK(!prwatch_parse_review("https://ghe.corp.example/a/b/pull/3", &r, focus, sizeof(focus)));
    CHECK(!prwatch_parse_review(nullptr, &r, focus, sizeof(focus)));
}

TEST(test_prwatch_review_prompt, "prwatch: /review prompt for repo URL and bare number") {
    PrRef r;
    Vec<char> out = {};
    CHECK(prwatch_parse_review("acme/widgets#12 check thread safety", &r, nullptr, 0));
    prwatch_review_prompt(&r, "check thread safety", &out);
    CHECK(has(&out, "Review pull request #12 (acme/widgets) and fix all findings."));
    CHECK(has(&out, "URL: https://github.com/acme/widgets/pull/12"));
    CHECK(has(&out, "Focus: check thread safety"));
    CHECK(has(&out, "gh pr view 12 --repo acme/widgets --comments"));
    CHECK(has(&out, "gh pr diff 12 --repo acme/widgets"));
    CHECK(has(&out, "gh api repos/acme/widgets/pulls/12/comments"));
    CHECK(has(&out, "push them to the PR's branch") && has(&out, "Do not merge the PR"));

    out.count = 0;
    CHECK(prwatch_parse_review("#5", &r, nullptr, 0));
    prwatch_review_prompt(&r, "", &out);
    CHECK(has(&out, "Review pull request #5 of this repository and fix all findings."));
    CHECK(!has(&out, "URL:") && !has(&out, "Focus:") && !has(&out, "--repo "));
    CHECK(has(&out, "gh pr view 5 --comments") && has(&out, "gh pr diff 5"));
    vec_free(&out);
}
