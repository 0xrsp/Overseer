// Pull request CI watch, the pure part (agent/prwatch.h): finding created pull requests in a transcript, parsing
// gh's answer, the poll state machine and the texts for the agent and the UI.
#include "agent/prwatch.h"
#include "zc/json.h"
#include "zc/str.h"
#include <stdio.h>
#include <string.h>

namespace {

constexpr u64 SEC = 1000, MIN = 60 * SEC;
constexpr u64 POLL_WAITING_MS = 15 * SEC;           // no checks on the head commit yet
constexpr u64 POLL_RUNNING_MS = 20 * SEC;           // checks running, the first FAST_FOR_MS
constexpr u64 POLL_RUNNING_SLOW_MS = 60 * SEC;
constexpr u64 FAST_FOR_MS = 15 * MIN;
constexpr u64 POLL_IDLE_MS = 60 * SEC;              // result reported: watching for a new push
constexpr u64 IDLE_FOR_MS = 60 * MIN;               // then paused until the agent pushes again
constexpr u64 NO_CHECKS_MS = 10 * MIN;              // no checks appeared: the repository has no CI for it
constexpr u64 RUN_MAX_MS = 6 * 60 * MIN;            // checks still running after this: give up
constexpr u32 ERRORS_MAX = 5;                       // gh failures in a row before giving up

bool is_alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
bool host_ch(char c) { return is_alnum(c) || c == '.' || c == '-'; }
bool name_ch(char c) { return is_alnum(c) || c == '.' || c == '-' || c == '_'; }
char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

// Case-insensitive search; the match's start or null.
const char* find_ci(const char* hay, const char* needle) {
    if (!hay) return nullptr;
    const size_t n = strlen(needle);
    for (const char* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < n && p[i] && lower(p[i]) == needle[i]) ++i;
        if (i == n) return p;
    }
    return nullptr;
}

// Reads a run of characters accepted by `ok` (1..cap-1 of them) at *p into out.
bool take(const char** p, const char* end, bool (*ok)(char), char* out, u32 cap) {
    u32 n = 0;
    while (*p + n < end && ok((*p)[n])) {
        if (n + 1 >= cap) return false;
        ++n;
    }
    if (!n) return false;
    memcpy(out, *p, n);
    out[n] = 0;
    *p += n;
    return true;
}

bool lit(const char** p, const char* end, const char* s) {
    const size_t n = strlen(s);
    if ((size_t)(end - *p) < n || memcmp(*p, s, n)) return false;
    *p += n;
    return true;
}

bool url_at(const char* p, const char* end, PrRef* out) {
    PrRef r = {};
    if (!lit(&p, end, "https://") || !take(&p, end, host_ch, r.host, sizeof(r.host)) || !lit(&p, end, "/") ||
        !take(&p, end, name_ch, r.owner, sizeof(r.owner)) || !lit(&p, end, "/") ||
        !take(&p, end, name_ch, r.repo, sizeof(r.repo)) || !lit(&p, end, "/pull/"))
        return false;
    u64 n = 0;
    u32 digits = 0;
    while (p < end && *p >= '0' && *p <= '9' && digits < 10) n = n * 10 + (u64)(*p++ - '0'), ++digits;
    if (!digits || n == 0 || n > 0xFFFFFFFFull || (p < end && is_alnum(*p))) return false;
    // github.com only: the URL comes from tool output, and gh would send an enterprise token (GH_ENTERPRISE_TOKEN)
    // to any other host it is pointed at.
    if (!str_ieq(r.host, "github.com")) return false;
    str_copy(r.host, sizeof(r.host), "github.com");
    r.number = (u32)n;
    snprintf(r.url, sizeof(r.url), "https://%s/%s/%s/pull/%u", r.host, r.owner, r.repo, r.number);
    *out = r;
    return true;
}

// `gh pr create` (or "gh.exe" / a quoted path ending in gh.exe) somewhere in s.
bool gh_subcommand(const char* s, const char* sub) {
    for (const char* at = find_ci(s, sub); at; at = find_ci(at + 1, sub)) {
        const char* b = at;
        // spaces and quotes, also JSON-escaped ones (`gh.exe\" pr create` in a call's arguments)
        while (b > s && (b[-1] == ' ' || b[-1] == '"' || b[-1] == '\'' || b[-1] == '\\')) --b;
        if (b == at) continue;      // needs a separator before "pr create"
        const char* e = b;
        if (e - s >= 4 && find_ci(e - 4, ".exe") == e - 4) e -= 4;
        if (e - s < 2 || lower(e[-2]) != 'g' || lower(e[-1]) != 'h') continue;
        if (e - s > 2 && (is_alnum(e[-3]) || e[-3] == '-' || e[-3] == '_')) continue;
        return true;
    }
    return false;
}

bool is_push(const char* name, const char* args) {
    const char* const texts[] = { args, name };
    for (const char* s : texts)
        for (const char* at = find_ci(s, "git"); at; at = find_ci(at + 1, "git")) {
            if (at > s && (is_alnum(at[-1]) || at[-1] == '-' || at[-1] == '_')) continue;
            const char* p = at + 3;
            if (find_ci(p, ".exe") == p) p += 4;
            // "git push", "git -C dir push": a push within the same command word list
            const char* push = find_ci(p, "push");
            if (!push || push - p > 200) continue;
            bool same_cmd = true;
            for (const char* q = p; q < push; ++q)
                if (*q == '&' || *q == '|' || *q == ';' || *q == '\n') same_cmd = false;
            if (same_cmd && (push[4] == 0 || !is_alnum(push[4])) && (push > p && !is_alnum(push[-1]))) return true;
        }
    return false;
}

// Copies untrusted text for the prompt / UI: control characters become spaces, cut on a UTF-8 boundary.
void clean_copy(char* out, u32 cap, const char* s) {
    if (!s) s = "";
    str_copy(out, cap, s);
    u32 n = (u32)strlen(out);
    if (n < strlen(s)) {        // cut: drop a split UTF-8 sequence
        while (n && ((u8)out[n - 1] & 0xC0) == 0x80) --n;
        if (n && (u8)out[n - 1] >= 0xC0) --n;
        out[n] = 0;
    }
    for (u32 i = 0; out[i]; ++i)
        if ((u8)out[i] < 0x20 || out[i] == 0x7F) out[i] = ' ';
}

bool web_url(const char* s) {
    if (!str_starts_with(s, "https://")) return false;
    for (const char* p = s; *p; ++p)
        if ((u8)*p <= 0x20 || *p == '"' || *p == '<' || *p == '>' || *p == '`' || (u8)*p >= 0x7F) return false;
    return true;
}

enum CheckKind : u8 { CK_PENDING, CK_PASSED, CK_FAILED };

// CheckRun: status (QUEUED, IN_PROGRESS, COMPLETED, ...) + conclusion; StatusContext: state.
u8 classify(const char* status, const char* conclusion, const char* state, bool is_run) {
    if (is_run) {
        if (!str_ieq(status, "COMPLETED")) return CK_PENDING;
        static const char* const BAD[] = { "FAILURE", "TIMED_OUT", "CANCELLED", "ACTION_REQUIRED", "STARTUP_FAILURE" };
        for (const char* b : BAD)
            if (str_ieq(conclusion, b)) return CK_FAILED;
        return CK_PASSED;   // SUCCESS, NEUTRAL, SKIPPED, STALE
    }
    if (str_ieq(state, "FAILURE") || str_ieq(state, "ERROR")) return CK_FAILED;
    if (str_ieq(state, "SUCCESS")) return CK_PASSED;
    return CK_PENDING;      // PENDING, EXPECTED
}

void short_sha(const char* head, char* out, u32 cap) { str_copy_n(out, cap, head, 7); }

}  // namespace

bool prwatch_pr_url(const char* text, u32 len, PrRef* out) {
    if (!text) return false;
    const char* end = text + len;
    for (const char* p = text; p + 8 < end; ++p) {
        p = (const char*)memchr(p, 'h', (size_t)(end - p));
        if (!p) return false;
        if (url_at(p, end, out)) return true;
    }
    return false;
}

static bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

bool prwatch_parse_target(const char* arg, PrRef* out) {
    if (!arg || !out) return false;
    while (is_ws(*arg)) ++arg;
    // Accept an optional leading "pr" word (e.g. "/watch pr 12", "/fix pr https://...").
    if (lower(arg[0]) == 'p' && lower(arg[1]) == 'r' && is_ws(arg[2])) {
        arg += 2;
        while (is_ws(*arg)) ++arg;
    }
    u32 len = (u32)strlen(arg);
    while (len && (is_ws(arg[len - 1]) || arg[len - 1] == '/')) --len;
    if (!len || len > 400) return false;
    const char* end = arg + len;
    if (str_starts_with(arg, "https://")) return url_at(arg, end, out);      // also .../pull/12/files, /checks
    PrRef r = {};
    const char* p = arg;
    const char* hash = (const char*)memchr(arg, '#', len);
    if (hash && hash > arg) {           // owner/repo#12
        if (!take(&p, hash, name_ch, r.owner, sizeof(r.owner)) || !lit(&p, hash, "/") ||
            !take(&p, hash, name_ch, r.repo, sizeof(r.repo)) || p != hash)
            return false;
        str_copy(r.host, sizeof(r.host), "github.com");
    }
    p = hash ? hash + 1 : arg;
    u64 n = 0;
    u32 digits = 0;
    while (p < end && *p >= '0' && *p <= '9' && digits < 10) n = n * 10 + (u64)(*p++ - '0'), ++digits;
    if (p != end || !digits || n == 0 || n > 0xFFFFFFFFull) return false;
    r.number = (u32)n;
    if (r.owner[0]) snprintf(r.url, sizeof(r.url), "https://github.com/%s/%s/pull/%u", r.owner, r.repo, r.number);
    *out = r;
    return true;
}

bool prwatch_parse_review(const char* arg, PrRef* out, char* focus, u32 focus_cap) {
    if (focus && focus_cap) focus[0] = 0;
    if (!arg || !out) return false;
    while (is_ws(*arg)) ++arg;
    // Accept an optional leading "pr" word (e.g. "/review pr 12", "/review pr https://...").
    if (lower(arg[0]) == 'p' && lower(arg[1]) == 'r' && is_ws(arg[2])) {
        arg += 2;
        while (is_ws(*arg)) ++arg;
    }
    if (!*arg) return false;
    const char* tok_end = arg;
    while (*tok_end && !is_ws(*tok_end)) ++tok_end;
    const u32 tok_len = (u32)(tok_end - arg);
    if (!tok_len || tok_len > 400) return false;
    char tok[404];
    memcpy(tok, arg, tok_len);
    tok[tok_len] = 0;
    if (!prwatch_parse_target(tok, out)) return false;
    if (focus && focus_cap) {
        const char* p = tok_end;
        while (is_ws(*p)) ++p;
        const char* end = p + strlen(p);
        while (end > p && is_ws(end[-1])) --end;
        u32 len = (u32)(end - p);
        if (len >= focus_cap) {
            len = focus_cap - 1;
            while (len > 0 && ((u8)p[len] & 0xC0) == 0x80) --len;
        }
        memcpy(focus, p, len);
        focus[len] = 0;
    }
    return true;
}

void prwatch_review_prompt(const PrRef* ref, const char* focus, Vec<char>* out) {
    if (!ref || !ref->number || !out) return;
    const bool has_repo = ref->owner[0] != 0;
    if (has_repo) {
        buf_printf(out, "Review pull request #%u (%s/%s) and fix all findings.\n", ref->number, ref->owner, ref->repo);
        if (ref->url[0]) buf_printf(out, "URL: %s\n", ref->url);
    } else {
        buf_printf(out, "Review pull request #%u of this repository and fix all findings.\n", ref->number);
    }
    if (focus && focus[0]) buf_printf(out, "Focus: %s\n", focus);
    buf_printf(out, "\n1. Inspect the PR metadata, discussion, inline review comments, and full diff (");
    if (has_repo) {
        buf_printf(out, "`gh pr view %u --repo %s/%s --comments`, `gh pr diff %u --repo %s/%s`, "
                        "`gh api repos/%s/%s/pulls/%u/comments`",
                   ref->number, ref->owner, ref->repo, ref->number, ref->owner, ref->repo,
                   ref->owner, ref->repo, ref->number);
    } else {
        buf_printf(out, "`gh pr view %u --comments`, `gh pr diff %u`, and inline review comments via `gh api`",
                   ref->number, ref->number);
    }
    buf_printf(out, "), and read surrounding code in the repository for full context.\n"
                    "2. Review thoroughly for correctness, bugs, edge cases, error handling, security, regressions, "
                    "missing tests, and project conventions, plus any unresolved review comments on the PR. Skip "
                    "trivial nitpicks that don't affect quality or project rules.\n"
                    "3. If there are valid findings, check out the PR's head branch before editing (verify this "
                    "repository matches the PR; use its existing git worktree if already checked out, or add a "
                    "worktree under `.overseer/worktrees/` for the PR branch rather than modifying the user's main "
                    "checkout). Automatically fix every valid finding, add or update tests as needed, and run the "
                    "relevant build and tests to verify.\n"
                    "4. Commit your fixes cleanly following the project's commit rules and push them to the PR's "
                    "branch (pushing is allowed for this; if push isn't permitted, leave the commits locally and "
                    "note it). Do not merge the PR. If no issues need fixing, make no commits or pushes.\n"
                    "5. Summarize concisely: findings fixed (files and lines), review comments addressed, "
                    "verification results, and anything left open that needs a user decision.\n");
}

bool prwatch_is_create(const char* name, const char* args) {
    if (find_ci(name, "create_pull_request") || find_ci(name, "createpullrequest") || find_ci(name, "pull_request_create")) return true;
    return gh_subcommand(args, "pr create") || gh_subcommand(name, "pr create");
}

bool prwatch_is_push(const char* name, const char* args) { return is_push(name, args); }

u32 prwatch_scan(const Transcript* t, u32 from, PrRef* out, u32 cap, bool* pushed) {
    u32 n = 0;
    if (pushed) *pushed = false;
    for (u32 m = from; m < t->msgs.count; ++m) {
        for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
            const Part* c = tr_part(t, m, i);
            if (c->kind != PART_TOOL_CALL || !c->id) continue;
            const char* name = tr_s(t, c->name);
            const char* args = tr_s(t, c->args);
            if (pushed && is_push(name, args)) *pushed = true;
            if (!prwatch_is_create(name, args)) continue;
            const char* id = tr_s(t, c->id);
            const char* result = nullptr;
            for (u32 mm = m; mm < t->msgs.count && !result; ++mm)
                for (u32 j = 0; j < t->msgs.data[mm].part_count && !result; ++j) {
                    const Part* r = tr_part(t, mm, j);
                    if (r->kind == PART_TOOL_RESULT && r->id && !strcmp(tr_s(t, r->id), id)) result = tr_s(t, r->text);
                }
            PrRef ref;
            if (!result || !prwatch_pr_url(result, (u32)strlen(result), &ref)) continue;
            bool dup = false;
            for (u32 k = 0; k < n && !dup; ++k) dup = !strcmp(out[k].url, ref.url);
            if (!dup && n < cap) out[n++] = ref;
        }
    }
    return n;
}

bool prwatch_parse_view(const char* json, u32 len, PrPoll* out) {
    *out = {};
    JsonDoc d = {};
    if (!json || !json_parse(&d, json, len) || json_kind(&d, 0) != JSON_OBJECT) {
        json_free(&d);
        return false;
    }
    const char* state = json_str(&d, json_get(&d, 0, "state"));
    const char* url = json_str(&d, json_get(&d, 0, "url"));
    if (web_url(url) && strlen(url) < sizeof(out->url)) str_copy(out->url, sizeof(out->url), url);
    bool ok = true;
    if (str_ieq(state, "OPEN")) out->state = PRS_OPEN;
    else if (str_ieq(state, "MERGED")) out->state = PRS_MERGED;
    else if (str_ieq(state, "CLOSED")) out->state = PRS_CLOSED;
    else ok = false;
    const char* head = json_str(&d, json_get(&d, 0, "headRefOid"));
    u32 hn = 0;
    while (head[hn] && hn + 1 < sizeof(out->head) && is_alnum(head[hn])) ++hn;
    str_copy_n(out->head, sizeof(out->head), head, hn);
    const u32 arr = json_get(&d, 0, "statusCheckRollup");
    if (ok && json_kind(&d, arr) == JSON_ARRAY) {
        for (u32 n = d.nodes.data[arr].first; n != JSON_NONE; n = d.nodes.data[n].next) {
            if (json_kind(&d, n) != JSON_OBJECT) continue;
            const u32 st = json_get(&d, n, "status");
            const bool run = st != JSON_NONE || !strcmp(json_str(&d, json_get(&d, n, "__typename")), "CheckRun");
            const u8 k = classify(json_str(&d, st), json_str(&d, json_get(&d, n, "conclusion")),
                                  json_str(&d, json_get(&d, n, "state")), run);
            ++out->total;
            if (k == CK_PENDING) ++out->pending;
            else if (k == CK_PASSED) ++out->passed;
            else ++out->failed;
            if (k != CK_FAILED || out->failed_listed >= PR_FAILED_MAX) continue;
            PrCheck* c = &out->failed_list[out->failed_listed++];
            char name[96];
            if (run) {
                const char* wf = json_str(&d, json_get(&d, n, "workflowName"));
                const char* job = json_str(&d, json_get(&d, n, "name"));
                if (wf[0] && job[0]) snprintf(name, sizeof(name), "%s / %s", wf, job);
                else str_copy(name, sizeof(name), job[0] ? job : wf);
            } else {
                str_copy(name, sizeof(name), json_str(&d, json_get(&d, n, "context")));
            }
            clean_copy(c->name, sizeof(c->name), name[0] ? name : "(unnamed check)");
            const char* url = json_str(&d, json_get(&d, n, run ? "detailsUrl" : "targetUrl"));
            if (web_url(url) && strlen(url) < sizeof(c->url)) str_copy(c->url, sizeof(c->url), url);
        }
    }
    json_free(&d);
    return ok;
}

u8 prwatch_step(PrWatch* w, const PrPoll* p, const char* err, u64 now) {
    if (pr_phase_ended(w->phase)) {
        w->next_ms = 0;
        return PRSTEP_CHANGED;
    }
    if (!p) {
        clean_copy(w->error, sizeof(w->error), err && err[0] ? err : "gh failed");
        if (++w->errors >= ERRORS_MAX) {
            w->phase = PRP_GAVE_UP;
            w->next_ms = 0;
        } else {
            w->next_ms = now + 30 * SEC * w->errors;
        }
        return PRSTEP_CHANGED;
    }
    w->errors = 0;
    w->error[0] = 0;
    if (!w->ref.owner[0]) {             // named by number: gh found it from the folder's git remote
        PrRef r;
        if (!prwatch_pr_url(p->url, (u32)strlen(p->url), &r) || r.number != w->ref.number) {
            w->phase = PRP_GAVE_UP;
            str_copy(w->error, sizeof(w->error), "not a github.com pull request");
            w->next_ms = 0;
            return PRSTEP_CHANGED;
        }
        w->ref = r;
    }
    if (p->state != PRS_OPEN) {
        w->phase = p->state == PRS_MERGED ? PRP_MERGED : PRP_CLOSED;
        w->report_due = false;
        w->last = *p;
        w->next_ms = 0;
        return PRSTEP_CHANGED;
    }
    if (strcmp(p->head, w->last.head) || !w->head_ms) {
        w->head_ms = now;           // a new commit (the agent pushed): its checks are watched from the start
        if (w->report_due && strcmp(w->reported, p->head)) w->report_due = false;
    }
    w->last = *p;
    const u64 age = now - w->head_ms;
    if (!p->total) {
        w->phase = PRP_WAITING;
        if (age >= NO_CHECKS_MS) {
            w->phase = PRP_NO_CHECKS;
            w->next_ms = 0;
        } else {
            w->next_ms = now + POLL_WAITING_MS;
        }
        return PRSTEP_CHANGED;
    }
    if (p->pending) {
        w->phase = PRP_RUNNING;
        if (age >= RUN_MAX_MS) {
            w->phase = PRP_GAVE_UP;
            str_copy(w->error, sizeof(w->error), "checks still running after 6 hours");
            w->next_ms = 0;
        } else {
            w->next_ms = now + (age < FAST_FOR_MS ? POLL_RUNNING_MS : POLL_RUNNING_SLOW_MS);
        }
        return PRSTEP_CHANGED;
    }
    w->phase = p->failed ? PRP_FAILED : PRP_PASSED;
    if (strcmp(w->reported, p->head)) {
        str_copy(w->reported, sizeof(w->reported), p->head);
        w->report_due = true;
        w->next_ms = now + POLL_IDLE_MS;
        return PRSTEP_REPORT;
    }
    // Reported already: look for a new push for a while, then wait for the agent to push (prwatch_resume).
    w->next_ms = age < IDLE_FOR_MS ? now + POLL_IDLE_MS : 0;
    return PRSTEP_CHANGED;
}

void prwatch_report(PrWatch* w, Vec<char>* out) {
    if (!w->report_due) return;
    w->report_due = false;
    if (w->fix == PRFIX_UNSET) w->fix = PRFIX_ASK;
    const PrPoll* p = &w->last;
    char sha[8];
    short_sha(p->head, sha, sizeof(sha));
    buf_printf(out, "[CI update from the app, not written by the user]\n");
    const char* by_user = w->by_user ? "The user asked the app to watch this pull request; you didn't open it in this "
                                       "conversation, so check out its branch before changing anything.\n" : "";
    if (!p->failed) {
        w->auto_rounds = 0;
        if (p->total == 1) buf_printf(out, "Pull request #%u (%s/%s): its check passed\n", w->ref.number, w->ref.owner, w->ref.repo);
        else buf_printf(out, "Pull request #%u (%s/%s): all %u checks passed\n", w->ref.number, w->ref.owner, w->ref.repo, p->total);
        buf_printf(out, "The CI checks of %s finished on commit %s and passed. Tell the user in a sentence and ask "
                        "whether to merge the pull request now. Don't merge it until they say so. End with a "
                        "`<suggested-replies>` block (no do-nothing option like \"Not yet\"):\n"
                        "<suggested-replies>\nMerge it\n</suggested-replies>\n", w->ref.url, sha);
        buf_printf(out, "%s", by_user);
        return;
    }
    buf_printf(out, "Pull request #%u (%s/%s): %u of %u checks failed\n", w->ref.number, w->ref.owner, w->ref.repo, p->failed, p->total);
    buf_printf(out, "The CI checks of %s finished on commit %s. Failed:\n", w->ref.url, sha);
    for (u32 i = 0; i < p->failed_listed; ++i)
        buf_printf(out, "- %s%s%s\n", p->failed_list[i].name, p->failed_list[i].url[0] ? " \xE2\x80\x94 " : "", p->failed_list[i].url);
    if (p->failed > p->failed_listed) buf_printf(out, "- and %u more\n", p->failed - p->failed_listed);
    buf_printf(out, "The logs: `gh pr checks %u --repo %s/%s`, then `gh run view <run id> --log-failed` for GitHub "
                    "Actions.\n", w->ref.number, w->ref.owner, w->ref.repo);
    buf_printf(out, "%s", by_user);
    if (w->fix == PRFIX_AUTO && w->auto_rounds < PR_AUTO_ROUNDS) {
        ++w->auto_rounds;
        buf_printf(out, "The user chose to have failing CI on this pull request fixed without being asked (automatic fix "
                        "round %u of %u). Find the cause in the logs, fix it, commit as the instructions say and push to "
                        "the pull request's branch: pushing it is allowed for this. The app watches the new run and tells "
                        "you how it ends. If the failure isn't caused by the change (a flaky test, the CI service, missing "
                        "secrets), push no workaround: tell the user what you found instead.\n", w->auto_rounds, PR_AUTO_ROUNDS);
        return;
    }
    if (w->fix == PRFIX_AUTO)
        buf_printf(out, "Automatic fixing stopped after %u rounds in a row that still failed. ", PR_AUTO_ROUNDS);
    buf_printf(out, "Look at why they failed, then tell the user briefly what failed and ask whether to fix it. Don't "
                    "change anything until they answer. End with a `<suggested-replies>` block (no do-nothing option "
                    "like \"Leave it\"):\n<suggested-replies>\nFix it\n</suggested-replies>\n");
}

void prwatch_status_text(const PrWatch* w, char* out, u32 cap) {
    const PrPoll* p = &w->last;
    switch (w->phase) {
    case PRP_WAITING:
        if (w->errors) snprintf(out, cap, "gh failed, retrying");
        else snprintf(out, cap, p->head[0] ? "waiting for checks" : "checking\xE2\x80\xA6");
        break;
    case PRP_RUNNING: snprintf(out, cap, "checks running \xC2\xB7 %u of %u done", p->total - p->pending, p->total); break;
    case PRP_PASSED: snprintf(out, cap, p->total == 1 ? "check passed" : "all %u checks passed", p->total); break;
    case PRP_FAILED: snprintf(out, cap, "%u of %u checks failed", p->failed, p->total); break;
    case PRP_MERGED: snprintf(out, cap, "merged"); break;
    case PRP_CLOSED: snprintf(out, cap, "closed"); break;
    case PRP_NO_CHECKS: snprintf(out, cap, "no CI checks"); break;
    default: snprintf(out, cap, "stopped watching%s%s", w->error[0] ? ": " : "", w->error); break;
    }
}
