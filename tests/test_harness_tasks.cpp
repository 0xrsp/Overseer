// Pure decoders for ACP RFD subagent_update and harness subagent/worker & background shell detection.
#include "acp/acp.h"
#include "agent/harness_tasks.h"
#include "zc/json.h"
#include "test.h"
#include <string.h>

static bool parse_sub(const char* json, AcpSubagentUpdate* out) {
    JsonDoc d = {};
    if (!json_parse(&d, json, (u32)strlen(json))) return false;
    const bool ok = acp_decode_subagent(&d, 0, out);
    // Keep strings alive? Caller copies/checks inside? Wait: json_free frees strings, so test helpers below hold JsonDoc.
    json_free(&d);
    return ok;
}

TEST(test_acp_decode_subagent, "acp: subagent_update RFD states, labels, errors") {
    {
        const char* j = R"J({"sessionUpdate":"subagent_update","sessionId":"sub-1","title":"code-reviewer","role":"reviewer","description":"reviewer","cwd":"C:/repo/.claude/worktrees/w1","state":{"state":"running"}})J";
        JsonDoc d = {};
        CHECK(json_parse(&d, j, (u32)strlen(j)));
        AcpSubagentUpdate u = {};
        CHECK(acp_decode_subagent(&d, 0, &u));
        CHECK(!strcmp(u.child_id, "sub-1"));
        CHECK(!strcmp(u.title, "code-reviewer"));
        CHECK(!strcmp(u.role, "reviewer"));
        CHECK(!strcmp(u.cwd, "C:/repo/.claude/worktrees/w1"));
        CHECK(u.has_state && u.state == ACP_SUB_RUNNING);
        json_free(&d);
    }
    {
        const char* j = R"J({"sessionUpdate":"subagent_update","sessionId":"sub-1","state":{"state":"requires_action"}})J";
        JsonDoc d = {};
        CHECK(json_parse(&d, j, (u32)strlen(j)));
        AcpSubagentUpdate u = {};
        CHECK(acp_decode_subagent(&d, 0, &u));
        CHECK(u.has_state && u.state == ACP_SUB_REQUIRES_ACTION);
        json_free(&d);
    }
    {
        const char* j = R"J({"sessionUpdate":"subagent_update","sessionId":"sub-1","state":{"state":"idle","stopReason":"error","error":{"code":-32603,"message":"rate limited"}}})J";
        JsonDoc d = {};
        CHECK(json_parse(&d, j, (u32)strlen(j)));
        AcpSubagentUpdate u = {};
        CHECK(acp_decode_subagent(&d, 0, &u));
        CHECK(u.has_state && u.state == ACP_SUB_IDLE);
        CHECK(!strcmp(u.stop_reason, "error"));
        CHECK(!strcmp(u.error, "rate limited"));
        json_free(&d);
    }
    {
        const char* j = R"J({"sessionUpdate":"subagent_update","sessionId":"sub-2","state":{"state":"idle","stopReason":"cancelled"}})J";
        JsonDoc d = {};
        CHECK(json_parse(&d, j, (u32)strlen(j)));
        AcpSubagentUpdate u = {};
        CHECK(acp_decode_subagent(&d, 0, &u));
        CHECK(u.has_state && u.state == ACP_SUB_IDLE && !strcmp(u.stop_reason, "cancelled"));
        json_free(&d);
    }
    {
        const char* j = R"J({"sessionUpdate":"subagent_update","sessionId":"sub-3","cwd":"C:/repo/sub"})J";
        JsonDoc d = {};
        CHECK(json_parse(&d, j, (u32)strlen(j)));
        AcpSubagentUpdate u = {};
        CHECK(acp_decode_subagent(&d, 0, &u));
        CHECK(!u.has_state && !strcmp(u.cwd, "C:/repo/sub"));
        json_free(&d);
    }
    {
        AcpSubagentUpdate u = {};
        CHECK(!parse_sub(R"J({"sessionUpdate":"subagent_update","title":"no-id"})J", &u));
    }
}

TEST(test_htask_detect_subagent, "harness_tasks: invoke_subagent, swarm, Agent/Task, spawn_agent") {
    HarnessSubEvent ev;

    // Antigravity invoke_subagent
    {
        const char* in = R"J({"Prompt":"Audit the auth code","Role":"Security Reviewer","TypeName":"research"})J";
        const char* res = "Launched subagent conversationId: abc-123-def.";
        CHECK(htask_detect_subagent("", "Run invoke_subagent", in, (u32)strlen(in), res, (u32)strlen(res), true, false, &ev));
        CHECK(ev.action == HSUB_START && ev.async_launch);
        CHECK(!strcmp(ev.desc, "Security Reviewer"));
        CHECK(!strcmp(ev.prompt, "Audit the auth code"));
        CHECK(!strcmp(ev.agent_id, "abc-123-def"));
    }

    // Antigravity manage_subagents kill & kill_all
    {
        const char* in = R"J({"Action":"kill","ConversationIds":["abc-123-def","xyz-789"]})J";
        CHECK(htask_detect_subagent("", "Run manage_subagents", in, (u32)strlen(in), nullptr, 0, true, false, &ev));
        CHECK(ev.action == HSUB_STOP && ev.name_count == 2);
        CHECK(!strcmp(ev.names[0], "abc-123-def") && !strcmp(ev.names[1], "xyz-789"));

        const char* in_all = R"J({"Action":"kill_all"})J";
        CHECK(htask_detect_subagent("", "Run manage_subagents", in_all, (u32)strlen(in_all), nullptr, 0, true, false, &ev));
        CHECK(ev.action == HSUB_STOP_ALL);
    }

    // Antigravity swarm add (sharded tasks) and kill
    {
        const char* in = R"J({"action":"add","name":"worker","brief":"Fix tests","tasks":["a.cpp","b.cpp","c.cpp"]})J";
        CHECK(htask_detect_subagent("", "Run swarm", in, (u32)strlen(in), nullptr, 0, false, false, &ev));
        CHECK(ev.action == HSUB_START && ev.async_launch && ev.name_count == 3);
        CHECK(!strcmp(ev.names[0], "worker-1") && !strcmp(ev.names[2], "worker-3"));

        const char* kill_in = R"J({"action":"kill","name":"worker-2"})J";
        CHECK(htask_detect_subagent("", "Run swarm", kill_in, (u32)strlen(kill_in), nullptr, 0, true, false, &ev));
        CHECK(ev.action == HSUB_STOP && ev.name_count == 1 && !strcmp(ev.names[0], "worker-2"));
    }

    // Claude Code Agent fallback (sync and background)
    {
        const char* in = R"J({"description":"Explore codebase","subagent_type":"Explore","prompt":"Find main.cpp"})J";
        CHECK(htask_detect_subagent("Agent", "Agent: Explore codebase", in, (u32)strlen(in), nullptr, 0, false, false, &ev));
        CHECK(ev.action == HSUB_START && !ev.async_launch && !strcmp(ev.desc, "Explore codebase"));

        const char* in_bg = R"J({"description":"Run tests","subagent_type":"general-purpose","prompt":"Run tests","run_in_background":true})J";
        const char* res_bg = "Async agent launched successfully. agentId: ag_42";
        CHECK(htask_detect_subagent("Agent", "Agent: Run tests", in_bg, (u32)strlen(in_bg), res_bg, (u32)strlen(res_bg), true, false, &ev));
        CHECK(ev.action == HSUB_START && ev.async_launch && !strcmp(ev.agent_id, "ag_42"));
    }

    // Codex spawn_agent + close_agent
    {
        const char* in = R"J({"role":"debugger","prompt":"Check crash"})J";
        CHECK(htask_detect_subagent("spawn_agent", "spawn_agent", in, (u32)strlen(in), nullptr, 0, false, false, &ev));
        CHECK(ev.action == HSUB_START && !strcmp(ev.desc, "debugger"));

        const char* close_in = R"J({"agent_id":"cdx-1"})J";
        CHECK(htask_detect_subagent("close_agent", "close_agent", close_in, (u32)strlen(close_in), nullptr, 0, true, false, &ev));
        CHECK(ev.action == HSUB_STOP && ev.name_count == 1 && !strcmp(ev.names[0], "cdx-1"));
    }

    // Non-subagent tools (including commands mentioning invoke_subagent / spawn_agent) are ignored
    {
        const char* in = R"J({"path":"src/main.cpp"})J";
        CHECK(!htask_detect_subagent("read", "Read src/main.cpp", in, (u32)strlen(in), nullptr, 0, true, false, &ev));

        const char* grep_in = R"J({"CommandLine":"git grep invoke_subagent src/"})J";
        CHECK(!htask_detect_subagent("", "Terminal git grep invoke_subagent src/", grep_in, (u32)strlen(grep_in), nullptr, 0, true, false, &ev));
    }
}

TEST(test_htask_detect_bgjob, "harness_tasks: background shells, log paths, stop, and notifications") {
    HarnessBgEvent ev;

    // Claude Code Bash run_in_background (and with [terminal ...] preamble)
    {
        const char* in = R"J({"command":"npm run dev","description":"Start dev server","run_in_background":true})J";
        const char* res = "[terminal term_1]\nCommand running in background with ID: b7x9k2. Output is being written to: C:\\Users\\me\\tasks\\b7x9k2.output";
        CHECK(htask_detect_bgjob("Bash", "Bash: npm run dev", in, (u32)strlen(in), res, (u32)strlen(res), true, false, &ev));
        CHECK(ev.action == HBG_START);
        CHECK(!strcmp(ev.ext_id, "b7x9k2"));
        CHECK(!strcmp(ev.description, "Start dev server"));
        CHECK(!strcmp(ev.command, "npm run dev"));
        CHECK(!strcmp(ev.log_path, "C:\\Users\\me\\tasks\\b7x9k2.output"));
    }

    // Claude Code Bash backgrounded mid-run without run_in_background
    {
        const char* in = R"J({"command":"cargo test","description":"Run suite"})J";
        const char* res = "Compiling crate v0.1.0\nCommand running in background with ID: bg_99.";
        CHECK(htask_detect_bgjob("Bash", "`cargo test`", in, (u32)strlen(in), res, (u32)strlen(res), true, false, &ev));
        CHECK(ev.action == HBG_START && !strcmp(ev.ext_id, "bg_99") && !strcmp(ev.command, "cargo test"));
    }

    // Claude Code TaskStop
    {
        const char* in = R"J({"task_id":"b7x9k2"})J";
        CHECK(htask_detect_bgjob("TaskStop", "TaskStop", in, (u32)strlen(in), "Stopped", 7, true, false, &ev));
        CHECK(ev.action == HBG_KILLED && !strcmp(ev.ext_id, "b7x9k2"));
    }

    // Claude Code TaskOutput completed
    {
        const char* in = R"J({"task_id":"b7x9k2"})J";
        const char* res = "status: completed\nexit code: 0\nAll tests passed";
        CHECK(htask_detect_bgjob("TaskOutput", "TaskOutput", in, (u32)strlen(in), res, (u32)strlen(res), true, false, &ev));
        CHECK(ev.action == HBG_EXITED && !strcmp(ev.ext_id, "b7x9k2") && ev.exit_code == 0);
    }

    // Antigravity run_command backgrounded (<conv-id>/task-N) + file:/// decoding
    {
        const char* in = R"J({"CommandLine":"cmake --build build","toolSummary":"Build project","WaitMsBeforeAsync":5000})J";
        const char* res = "Tool is running as a background task with task id: 89a71737-6105-47e6/task-88\nTask logs are available at: file:///C:/Users/me/my%20logs/task-88.txt";
        CHECK(htask_detect_bgjob("", "Run run_command", in, (u32)strlen(in), res, (u32)strlen(res), true, false, &ev));
        CHECK(ev.action == HBG_START);
        CHECK(!strcmp(ev.ext_id, "89a71737-6105-47e6/task-88"));
        CHECK(!strcmp(ev.description, "Build project"));
        CHECK(!strcmp(ev.command, "cmake --build build"));
        CHECK(!strcmp(ev.log_path, "C:/Users/me/my logs/task-88.txt"));
    }

    // Antigravity manage_task kill, status exited, and empty list reconciliation
    {
        const char* in = R"J({"Action":"kill","TaskId":"task-88"})J";
        CHECK(htask_detect_bgjob("", "Run manage_task", in, (u32)strlen(in), "Killed", 6, true, false, &ev));
        CHECK(ev.action == HBG_KILLED && !strcmp(ev.ext_id, "task-88"));

        const char* st_in = R"J({"Action":"status","TaskId":"task-88"})J";
        const char* st_res = "Task task-88 exited with exit code 2";
        CHECK(htask_detect_bgjob("", "Run manage_task", st_in, (u32)strlen(st_in), st_res, (u32)strlen(st_res), true, false, &ev));
        CHECK(ev.action == HBG_EXITED && !strcmp(ev.ext_id, "task-88") && ev.exit_code == 2);

        const char* list_in = R"J({"Action":"list"})J";
        const char* list_res = "No background tasks are currently running.";
        CHECK(htask_detect_bgjob("", "Run manage_task", list_in, (u32)strlen(list_in), list_res, (u32)strlen(list_res), true, false, &ev));
        CHECK(ev.action == HBG_EXITED && !strcmp(ev.ext_id, "*"));
    }

    // Claude Code <task-notification> and Antigravity <SYSTEM_MESSAGE>
    {
        const char* n1 = "<task-notification>\n<task-id>b7x9k2</task-id>\n<status>completed</status>\n</task-notification>";
        CHECK(htask_detect_notification(n1, (u32)strlen(n1), &ev));
        CHECK(ev.action == HBG_EXITED && !strcmp(ev.ext_id, "b7x9k2") && ev.exit_code == 0);

        const char* n2 = "<task-notification><task-id>b7x9k2</task-id><status>killed</status></task-notification>";
        CHECK(htask_detect_notification(n2, (u32)strlen(n2), &ev));
        CHECK(ev.action == HBG_KILLED && !strcmp(ev.ext_id, "b7x9k2"));

        const char* n3 = "<SYSTEM_MESSAGE>\n[Message] sender=89a71737/task-88 content=Task id \"89a71737/task-88\" finished with result:\nCommand exited with code 0.\n</SYSTEM_MESSAGE>";
        CHECK(htask_detect_notification(n3, (u32)strlen(n3), &ev));
        CHECK(ev.action == HBG_EXITED && !strcmp(ev.ext_id, "89a71737/task-88") && ev.exit_code == 0);
    }

    // Foreground commands, file reads, and grep/diff outputs containing marker text are ignored
    {
        const char* in = R"J({"command":"git status"})J";
        const char* res = "On branch dev";
        CHECK(!htask_detect_bgjob("Bash", "Bash: git status", in, (u32)strlen(in), res, (u32)strlen(res), true, false, &ev));

        // Reading a source file that contains both marker strings
        const char* read_in = R"J({"Path":"K:/source/multi-acc-ade/src/agent/harness_tasks.cpp"})J";
        const char* read_res =
            "341: find_ci(result_text, result_len, \"Command running in background with ID: b7x9k2\");\n"
            "342: Tool is running as a background task with task id: task-88.\n";
        CHECK(!htask_detect_bgjob("", "File /K:/source/multi-acc-ade/src/agent/harness_tasks.cpp",
                                 read_in, (u32)strlen(read_in), read_res, (u32)strlen(read_res), true, false, &ev));

        // Foreground Antigravity run_command printing marker strings in stdout
        const char* agy_fg_in = R"J({"CommandLine":"git diff","toolSummary":"Show diff","WaitMsBeforeAsync":5000})J";
        const char* agy_fg_res =
            "Command exited with code 0.\n\nCommand output:\n"
            "Tool is running as a background task with task id: task-88.\n"
            "Command running in background with ID: b7x9k2\n";
        CHECK(!htask_detect_bgjob("", "Run run_command", agy_fg_in, (u32)strlen(agy_fg_in),
                                 agy_fg_res, (u32)strlen(agy_fg_res), true, false, &ev));

        // Foreground Claude Bash git grep / diff printing marker strings in stdout
        const char* bash_grep_in = R"J({"command":"git grep background src/"})J";
        const char* bash_grep_res =
            "src/agent/harness_tasks.cpp:341: Command running in background with ID: b7x9k2\n"
            "tests/test_harness_tasks.cpp:176: Tool is running as a background task with task id: task-88.\n";
        CHECK(!htask_detect_bgjob("Bash", "Bash: git grep", bash_grep_in, (u32)strlen(bash_grep_in),
                                 bash_grep_res, (u32)strlen(bash_grep_res), true, false, &ev));
    }
}
