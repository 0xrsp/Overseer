#pragma once
// Pure detection of subagents / workers and background shell tasks emitted by ACP harnesses (Claude Code, Antigravity,
// Codex) through tool calls and notifications (no <windows.h>; unit tested with recorded payloads).
#include "zc/types.h"

enum HarnessSubAction : u8 { HSUB_NONE, HSUB_START, HSUB_STOP, HSUB_STOP_ALL };

struct HarnessSubEvent {
    u8 action;                  // HarnessSubAction
    bool async_launch;          // launch tool returns right away while the worker keeps running
    char desc[128];             // display title (role / description / worker name)
    char prompt[1024];          // initial prompt / brief for the subagent transcript
    char agent_id[128];         // secondary id from input / result (conversationId / agentId / worker name)
    char names[8][64];          // HSUB_START: worker names (e.g. swarm n/tasks); HSUB_STOP: targets to stop
    u32 name_count;
};

enum HarnessBgAction : u8 { HBG_NONE, HBG_START, HBG_EXITED, HBG_KILLED };

struct HarnessBgEvent {
    u8 action;                  // HarnessBgAction
    char ext_id[128];           // harness's task / shell id ("" -> fall back to tool call id)
    char description[160];
    char command[512];
    char log_path[512];         // local path to live output file when reported by the harness
    i32 exit_code;
};

// Inspects an ACP tool call / update for subagent or swarm worker lifecycle events.
bool htask_detect_subagent(const char* tool_name, const char* title, const char* raw_input, u32 raw_input_len,
                           const char* result_text, u32 result_len, bool is_final, bool failed, HarnessSubEvent* out);

// Inspects an ACP tool call / update for background shell task start / exit / kill events.
bool htask_detect_bgjob(const char* tool_name, const char* title, const char* raw_input, u32 raw_input_len,
                        const char* result_text, u32 result_len, bool is_final, bool failed, HarnessBgEvent* out);

// Inspects a text chunk (e.g. <task-notification>) for a background task completion.
bool htask_detect_notification(const char* text, u32 len, HarnessBgEvent* out);
