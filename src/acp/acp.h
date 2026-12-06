#pragma once
// ACP (Agent Client Protocol) v1 client: drives a harness (claude-agent-acp, codex-acp, `agy acp`) over JSON-RPC
// on its stdio (DESIGN.md §1). v2 is preview and not spoken: an agent answering another version fails acp_start.
//
//   AcpOpts o = {}; o.cmdline = cmd; o.events = { me, on_update, on_permission, ... };
//   AcpClient* c = acp_start(&o, err, cap);                 // spawn + initialize
//   AcpSessionInfo* s = (AcpSessionInfo*)calloc(1, sizeof *s);
//   acp_session_new(c, &params, s, err, cap);               // sessionId + modes / config options / models
//   acp_prompt(c, s->session_id, blocks, n, &stop, err, cap);   // updates stream through on_update meanwhile
//
// Threads: on_update / on_permission / on_permission_cancelled / on_file_written run on the agent's reader thread
// (keep them short: copy what you need, post to the UI). on_closed may also run on a thread-pool thread. Prompt
// completion callbacks run on the reader thread. Every other function may be called from any thread; acp_prompt
// and the session calls block their caller (an agent worker), never call them from the event callbacks.
// The client serves fs/read_text_file and fs/write_text_file inside each session's cwd, its additional directories
// and AcpOpts.roots (bounded sizes); terminal/* and unknown methods answer "method not found".
#include "llm/stream.h"

constexpr u32 ACP_PROTOCOL_VERSION = 1;

// ---- content ----
enum AcpContentType : u8 { ACP_TEXT, ACP_IMAGE, ACP_AUDIO, ACP_RESOURCE_LINK, ACP_RESOURCE, ACP_CONTENT_UNKNOWN };

// A prompt content block (input). Send image / audio / resource only when the agent advertises them (AcpAgentInfo).
struct AcpBlock {
    u8 type;                    // AcpContentType
    const char* text;           // TEXT; RESOURCE: text contents (or null with data_b64)
    const char* mime;           // IMAGE / AUDIO / RESOURCE / RESOURCE_LINK (optional for the links)
    const char* data_b64;       // IMAGE / AUDIO; RESOURCE blob
    const char* uri;            // RESOURCE_LINK / RESOURCE (required); IMAGE (optional)
    const char* name;           // RESOURCE_LINK (required)
};

// Received content (pointers valid during the callback only; strings NUL-terminated, "" when absent).
struct AcpContent {
    u8 type;                    // AcpContentType
    const char* text;           // TEXT; RESOURCE text
    u32 text_len;
    const char* data;           // IMAGE / AUDIO base64; RESOURCE blob
    u32 data_len;
    const char* mime;
    const char* uri;
    const char* name;
};

// ---- session updates ----
enum AcpToolKind : u8 {
    ACP_KIND_OTHER, ACP_KIND_READ, ACP_KIND_EDIT, ACP_KIND_DELETE, ACP_KIND_MOVE, ACP_KIND_SEARCH, ACP_KIND_EXECUTE,
    ACP_KIND_THINK, ACP_KIND_FETCH, ACP_KIND_SWITCH_MODE,
};
enum AcpToolStatus : u8 { ACP_TOOL_PENDING, ACP_TOOL_IN_PROGRESS, ACP_TOOL_COMPLETED, ACP_TOOL_FAILED };
enum AcpToolContentType : u8 { ACP_TC_CONTENT, ACP_TC_DIFF, ACP_TC_TERMINAL, ACP_TC_OTHER };

struct AcpToolContent {
    u8 type;                    // AcpToolContentType
    AcpContent content;         // CONTENT
    const char* path;           // DIFF
    const char* old_text;       // DIFF: null for a new file
    u32 old_len;
    const char* new_text;
    u32 new_len;
    const char* terminal_id;    // TERMINAL
};
struct AcpLocation {
    const char* path;
    u32 line;                   // 1-based; 0 = none
};
struct AcpPlanEntry {
    const char* content;
    const char* priority;       // "high" / "medium" / "low"
    const char* status;         // "pending" / "in_progress" / "completed"
};
struct AcpCommand {
    const char* name;
    const char* description;
    const char* hint;           // input.hint ("" when the command takes no input)
};

constexpr u32 ACP_MAX_TOOL_CONTENT = 32;
constexpr u32 ACP_MAX_LOCATIONS = 32;
constexpr u32 ACP_MAX_PLAN = 64;
constexpr u32 ACP_MAX_COMMANDS = 128;

// tool_call (every field) / tool_call_update (only the has_* fields changed).
struct AcpToolCall {
    const char* id;
    const char* title;
    const char* name;           // programmatic tool name ("" when absent)
    u8 kind;                    // AcpToolKind
    u8 status;                  // AcpToolStatus
    bool has_title, has_kind, has_status, has_content, has_locations;
    const AcpToolContent* content;
    u32 content_count;
    const AcpLocation* locations;
    u32 location_count;
    const char* raw_input;      // compact JSON, null when absent
    u32 raw_input_len;
    const char* raw_output;
    u32 raw_output_len;
};

// ---- session configuration (copied, bounded) ----
constexpr u32 ACP_MAX_MODES = 16;
constexpr u32 ACP_MAX_CONFIG = 16;
constexpr u32 ACP_MAX_VALUES = 256;
constexpr u32 ACP_MAX_MODELS = 64;

struct AcpMode {
    char id[64];
    char name[96];
    char description[256];
};
struct AcpModes {
    AcpMode modes[ACP_MAX_MODES];
    u32 count;
    char current[64];
};
struct AcpSelectValue {
    char value[128];
    char name[128];
    char group[64];             // "" when ungrouped
};
struct AcpConfigOption {
    char id[64];
    char name[96];
    char category[32];          // "mode", "model", "model_config", "thought_level", "speed", "_custom", ""
    char type[16];              // "select" / "boolean" (others are skipped)
    char current[128];          // select: current value
    bool current_bool;          // boolean
    u32 first_value, value_count;   // into AcpConfig.values
};
struct AcpConfig {
    AcpConfigOption options[ACP_MAX_CONFIG];
    u32 count;
    AcpSelectValue values[ACP_MAX_VALUES];
    u32 value_count;
};
struct AcpModel {
    char id[128];
    char name[128];
};
// The older (unstable) model list some adapters still send: `models` + session/set_model.
struct AcpModels {
    AcpModel models[ACP_MAX_MODELS];
    u32 count;
    char current[128];
};

enum AcpUpdateKind : u8 {
    ACP_UPD_USER_CHUNK,         // content, message_id
    ACP_UPD_AGENT_CHUNK,
    ACP_UPD_THOUGHT_CHUNK,
    ACP_UPD_TOOL_CALL,          // tool
    ACP_UPD_TOOL_CALL_UPDATE,   // tool
    ACP_UPD_PLAN,               // plan
    ACP_UPD_COMMANDS,           // commands (available_commands_update)
    ACP_UPD_MODE,               // mode_id (current_mode_update)
    ACP_UPD_CONFIG,             // config (config_option_update: the complete state)
    ACP_UPD_USAGE,              // used / size / cost
    ACP_UPD_SESSION_INFO,       // title
    ACP_UPD_SUBAGENT,           // subagent (RFD subagent_update: child session lifecycle)
};

enum AcpSubState : u8 { ACP_SUB_NONE, ACP_SUB_RUNNING, ACP_SUB_REQUIRES_ACTION, ACP_SUB_IDLE, ACP_SUB_UNKNOWN };

struct AcpSubagentUpdate {
    const char* child_id;       // update.sessionId
    const char* title;          // update.title ("" when absent)
    const char* role;           // update.role ("" when absent)
    const char* description;    // update.description ("" when absent)
    const char* cwd;            // update.cwd ("" when absent)
    bool has_state;
    u8 state;                   // AcpSubState
    const char* stop_reason;    // state.stopReason: "end_turn" / "cancelled" / "error" / ""
    const char* error;          // state.error.message ("" when absent)
};

// Subscription rate-limit state an agent attaches to usage_update (claude-agent-acp: `_meta["_claude/rateLimit"]`,
// the Agent SDK's SDKRateLimitInfo from Claude Code's rate_limit_event). Untrusted: bounded, garbage ignored.
enum AcpLimitStatus : u8 { ACP_LIMIT_UNKNOWN, ACP_LIMIT_ALLOWED, ACP_LIMIT_WARNING, ACP_LIMIT_REJECTED };
struct AcpRateLimit {
    bool has;
    u8 status;                  // AcpLimitStatus
    char type[32];              // rateLimitType: "five_hour", "seven_day", "seven_day_opus", "overage", ... ("" none)
    f64 utilization;            // as sent (a fraction 0..1 or a percent); < 0 = not sent
    u64 resets_ms;              // resetsAt (epoch seconds or ms on the wire) as unix ms; 0 = not sent
    bool overage;               // isUsingOverage
};

struct AcpUpdate {
    u8 kind;                    // AcpUpdateKind
    const char* session_id;
    const char* message_id;     // chunks ("" when absent)
    AcpContent content;
    AcpToolCall tool;
    const AcpPlanEntry* plan;
    u32 plan_count;
    const AcpCommand* commands;
    u32 command_count;
    const char* mode_id;
    const AcpConfig* config;
    u64 used, size;             // tokens in context / context size
    bool has_used, has_size;
    f64 cost;
    const char* currency;       // null when no cost was sent
    const char* title;
    AcpRateLimit rate;          // USAGE: rate-limit state (rate.has false when none)
    const char* usage_model;    // USAGE: `_meta["_claude/model"]` ("" when absent)
    AcpSubagentUpdate subagent; // SUBAGENT: child session announcement / state change
};

// Token usage of one prompt turn, from the session/prompt response's `usage` (ACP, unstable; claude-agent-acp
// fills it per turn). has = false when the agent sent none.
struct AcpTurnUsage {
    bool has;
    u64 input, output, cache_read, cache_write, total;
};

// ---- permission requests ----
enum AcpPermKind : u8 { ACP_ALLOW_ONCE, ACP_ALLOW_ALWAYS, ACP_REJECT_ONCE, ACP_REJECT_ALWAYS, ACP_PERM_OTHER };
constexpr u32 ACP_MAX_PERM_OPTIONS = 8;
struct AcpPermOption {
    char id[128];
    char name[256];
    u8 kind;                    // AcpPermKind
};
struct AcpPermissionRequest {
    u64 token;                  // answer with acp_permission_respond (any thread, any time)
    const char* session_id;
    AcpToolCall tool;           // what it is about (valid during the callback)
    AcpPermOption options[ACP_MAX_PERM_OPTIONS];
    u32 option_count;
};

struct AcpEvents {
    void* user;
    void (*on_update)(void* user, const AcpUpdate* u);
    void (*on_permission)(void* user, const AcpPermissionRequest* req);
    void (*on_permission_cancelled)(void* user, u64 token);    // withdrawn by the agent or by acp_cancel; may be null
    void (*on_file_written)(void* user, const char* path);     // after a successful fs/write_text_file; may be null
    void (*on_closed)(void* user, const char* why);            // the agent process ended; may be null
    bool (*may_write)(void* user);      // fs/write_text_file allowed right now (false in plan mode); null = always
};

struct AcpOpts {
    const char* cmdline;        // build with cmdline_arg (agent/proc.h)
    const char* cwd;            // process working directory (null = inherit)
    const char* const* env;     // "NAME=VALUE" (CLAUDE_CONFIG_DIR, CODEX_HOME, ...)
    u32 env_count;
    const char* const* roots;   // extra folders fs/* may touch besides each session's cwd / additional dirs
    u32 root_count;
    const char* const* ro_roots;// extra folders fs/read_text_file may read (never fs/write_text_file: skill folders)
    u32 ro_root_count;
    const char* path_prepend;   // prepended to the agent's PATH (bundled tools); null = unchanged
    u32 start_timeout_ms;       // spawn + initialize (0 = 60 s)
    u32 request_timeout_ms;     // session/new, set_mode, ... (0 = 120 s); prompts have none
    bool terminal_auth;         // advertise auth.terminal: the app can rerun the agent command in a terminal tab
    AcpEvents events;
};

struct AcpAuthMethod {
    char id[64];
    char name[128];
    char description[256];
    char type[16];              // "agent" (authenticate) / "terminal" (run the agent with `args` in a terminal) / ...
    char args[512];             // terminal: arguments to append, one per line
    char env[512];              // terminal: NAME=VALUE per line
};

struct AcpAgentInfo {
    u32 protocol_version;
    char name[64];
    char title[128];
    char version[64];
    bool load_session, resume_session, close_session, list_sessions;
    bool prompt_image, prompt_audio, prompt_embedded;
    bool mcp_http, mcp_sse;
    bool system_prompt, system_prompt_override, additional_dirs, logout;
    AcpAuthMethod auth[8];
    u32 auth_count;
};

enum AcpStop : u8 { ACP_STOP_END_TURN, ACP_STOP_MAX_TOKENS, ACP_STOP_MAX_TURN_REQUESTS, ACP_STOP_REFUSAL, ACP_STOP_CANCELLED, ACP_STOP_ERROR };

// MCP servers handed to the agent on session/new / load.
struct AcpMcpServer {
    bool http;                  // HTTP transport (only when the agent advertises mcp_http)
    const char* name;
    const char* command;        // stdio: absolute program path
    const char* const* args;
    u32 arg_count;
    const char* const* env;     // "NAME=VALUE"
    u32 env_count;
    const char* url;            // http
    const char* const* headers; // "Name: value"
    u32 header_count;
};

struct AcpSessionParams {
    const char* cwd;            // absolute; the session's primary root
    const AcpMcpServer* mcp;
    u32 mcp_count;
    const char* const* extra_dirs;      // absolute; sent as additionalDirectories when advertised (fs roots always)
    u32 extra_dir_count;
    const char* system_prompt;  // appended instructions; sent only when the agent advertises systemPrompt
    const char* meta_json;      // raw `_meta` object for adapter extensions (e.g. claude's systemPrompt.append); may be null
};

// session/new / load result. Large (~120 KB): allocate on the heap.
struct AcpSessionInfo {
    char session_id[128];
    bool has_modes, has_config, has_models;
    AcpModes modes;
    AcpConfig config;
    AcpModels models;
};

struct AcpClient;

AcpClient* acp_start(const AcpOpts* o, char* err, u32 cap);
// Closes stdin, waits briefly, ends the process tree, frees the client. Pending calls fail.
void acp_close(AcpClient* c);
const AcpAgentInfo* acp_agent_info(const AcpClient* c);
bool acp_alive(AcpClient* c);
void acp_stderr(AcpClient* c, Vec<char>* out);         // last 64 KiB of the agent's stderr
// True when a process in the agent's tree (its job) runs one of these programs ("bash.exe"; case-insensitive).
bool acp_runs_any(AcpClient* c, const char* const* exe_names, u32 n);

bool acp_authenticate(AcpClient* c, const char* method_id, char* err, u32 cap);
bool acp_session_new(AcpClient* c, const AcpSessionParams* p, AcpSessionInfo* out, char* err, u32 cap);
// session/load (agent_info.load_session): history replays through on_update before this returns.
bool acp_session_load(AcpClient* c, const char* session_id, const AcpSessionParams* p, AcpSessionInfo* out, char* err, u32 cap);

// session/prompt. Async: `fn` gets the stop reason (or ACP_STOP_ERROR + message) exactly once — on the reader thread,
// or right away on this thread when the request couldn't be sent. False (fn not called) only when out of memory.
// The blocking form waits for the stop reason; false with a message for ACP_STOP_ERROR.
typedef void (*AcpPromptDone)(void* user, u8 stop, const char* error);
bool acp_prompt_async(AcpClient* c, const char* session_id, const AcpBlock* blocks, u32 n, AcpPromptDone fn, void* user,
                      char* err, u32 cap);
bool acp_prompt(AcpClient* c, const char* session_id, const AcpBlock* blocks, u32 n, u8* stop, char* err, u32 cap);
// Same with the turn's token usage (usage->has false when the agent sent none / on errors).
typedef void (*AcpPromptDoneEx)(void* user, u8 stop, const char* error, const AcpTurnUsage* usage);
bool acp_prompt_async_ex(AcpClient* c, const char* session_id, const AcpBlock* blocks, u32 n, AcpPromptDoneEx fn, void* user,
                         char* err, u32 cap);
// session/set_title and session/delete (unstable; claude-agent-acp serves both). False with a message when the
// agent refuses / doesn't know them.
bool acp_session_set_title(AcpClient* c, const char* session_id, const char* title, char* err, u32 cap);
bool acp_session_delete(AcpClient* c, const char* session_id, char* err, u32 cap);
// session/cancel (notification); pending permission requests of the session are answered "cancelled".
void acp_cancel(AcpClient* c, const char* session_id);

bool acp_set_mode(AcpClient* c, const char* session_id, const char* mode_id, char* err, u32 cap);
// session/set_config_option; `out` (optional) receives the complete new state.
bool acp_set_config(AcpClient* c, const char* session_id, const char* config_id, const char* value, AcpConfig* out, char* err, u32 cap);
bool acp_set_config_bool(AcpClient* c, const char* session_id, const char* config_id, bool value, AcpConfig* out, char* err, u32 cap);
// session/set_model: the unstable method behind AcpSessionInfo.models (prefer a "model" config option).
bool acp_set_model(AcpClient* c, const char* session_id, const char* model_id, char* err, u32 cap);

// Answers a permission request: option_id null = "cancelled". Unknown / already answered tokens are ignored.
void acp_permission_respond(AcpClient* c, u64 token, const char* option_id);

// ---- llm/stream.h adapter: agent message / thought chunks → text / thinking blocks ----
struct AcpStreamState {
    bool started;
    u8 open_kind;               // PartKind of the open block, 0xFF = none
    u32 open_index, next_index;
    char message_id[128];
};
void acp_stream_init(AcpStreamState* s);
// SEV_START once, then one block per run of the same kind / message id. Other updates are ignored.
void acp_update_to_stream(AcpStreamState* s, const AcpUpdate* u, const StreamSink* sink);
// Closes the open block and emits SEV_STOP (or SEV_ERROR for ACP_STOP_ERROR with `error`).
void acp_stream_finish(AcpStreamState* s, u8 acp_stop, const char* error, const StreamSink* sink);
u8 acp_stop_reason(u8 acp_stop);    // AcpStop → StopReason

// ---- pure decoders (exposed for tests) ----
struct JsonDoc;
// `obj` = an SDKRateLimitInfo object; false (out cleared) when it isn't an object with a known status.
bool acp_decode_rate_limit(const JsonDoc* d, u32 obj, AcpRateLimit* out);
// `obj` = a session/prompt result; out->has false when it carries no usage object.
void acp_decode_turn_usage(const JsonDoc* d, u32 obj, AcpTurnUsage* out);
// `upd` = a session/update `update` object with sessionUpdate == "subagent_update". False when sessionId is missing.
bool acp_decode_subagent(const JsonDoc* d, u32 upd, AcpSubagentUpdate* out);
