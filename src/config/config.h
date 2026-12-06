#pragma once
// App settings: multi-acc-ade.ini (location: project/paths.h) + instructions.md beside it.
//
//   [General]   Theme, DefaultAccount, DefaultMode, Shell, FontSize, UiZoom, CloseToTray, Peregrine,
//               CheckUpdates, SkipUpdateTag, SearchArchived,
//               AgentsMd / ClaudeMd / GeminiMd (instruction files read by default)
//               (old files: DefaultModel / DefaultEffort are migrated into [Defaults] when it is missing)
//   [Defaults]  <slot>=<model>:<effort> per provider / harness: Anthropic, OpenAI, Google, ClaudeCode, Codex,
//               Antigravity (model "" = the first model the account offers)
//   [Permission] Rule=<line> repeated (opaque here; the permission engine parses them)
//   [McpServer] repeated: Name, Command, Arg= repeated, Env=NAME=VALUE repeated, Url, Enabled
//   [Window]    X, Y, W, H, Maximized
// Unknown keys are ignored and not written back (ini.h). Config is large (fixed arrays): keep it static or on the heap.
#include "zc/vec.h"

constexpr f32 CONFIG_FONT_SIZE_DEFAULT = 17.0f;    // px at 100 % (the style's base is 15 px: font_size / 15 scales text only)
constexpr f32 CONFIG_UI_ZOOM_DEFAULT = 1.2f, CONFIG_UI_ZOOM_MIN = 0.5f, CONFIG_UI_ZOOM_MAX = 3.0f;
constexpr u32 CONFIG_RULE_MAX = 256;
constexpr u32 CONFIG_RULE_LEN = 256;
constexpr u32 CONFIG_MCP_MAX = 32;

struct McpServerConf {
    char name[64];
    char command[1024];     // stdio transport: program (+ args below)
    char args[2048];        // one argument per line ('\n'-separated)
    char env[2048];         // NAME=VALUE per line ('\n'-separated)
    char url[1024];         // streamable HTTP transport
    bool enabled;
};

// Settings → Models: the model + effort a session starts with on an account that has none of its own.
enum ModelSlot : u8 { MSLOT_ANTHROPIC, MSLOT_OPENAI, MSLOT_GOOGLE, MSLOT_CLAUDE_CODE, MSLOT_CODEX, MSLOT_AGY, MSLOT_COUNT };
struct ModelDefault {
    char model[96];                 // "" = the first model the account offers (harness: the agent's current one)
    u8 effort;                      // Effort (llm/ids.h); always concrete (never EFF_DEFAULT)
};
const char* config_slot_key(u8 slot);       // ini key: "Anthropic", ..., "ClaudeCode", "Codex", "Antigravity"
const char* config_slot_name(u8 slot);      // display name: "Anthropic", ..., "Claude Code", ...
// Built-in default: Anthropic Opus 5.5 / high, Google Gemini 4 Neon / high, OpenAI the first current model /
// medium, Claude Code "opus" (its alias for Opus 5.5) / high, Codex its first model / medium, Antigravity / high.
void config_slot_builtin(u8 slot, ModelDefault* out);

struct Config {
    // [General]
    char theme[32];
    u32 default_account;            // 0 = none
    char default_mode[32];          // permission mode name ("plan", "ask", "auto-edit", "full")
    char shell[1024];               // agent shell override (bash.exe path); "" = detect Git Bash
    bool read_agents_md, read_claude_md, read_gemini_md;
    bool worktrees;                 // agents make code changes in a git worktree (project/worktrees.h)
    bool ai_titles;                 // a fast model names new sessions from their first prompt (agent/title.h)
    bool watch_pr_ci;               // watch the CI of pull requests agents open and tell them the result (agent/prwatch.h)
    bool close_to_tray;             // the window's X hides it to a tray icon (agents keep running) instead of quitting
    bool peregrine;                 // opt-in built-in Peregrine reverse-engineering MCP server (default off)
    bool check_updates;             // check GitHub releases for a newer Overseer on startup (app/update.h)
    char skip_update_tag[64];       // release tag the user chose to skip (e.g. "v0.6.0")
    bool editor_vim;                // Vim keybindings in the built-in pop-out text/markdown editor
    u8 editor_md_mode;              // default Markdown view mode (EditorMdMode: 0=raw, 1=preview, 2=split)
    bool editor_word_wrap;          // word wrap in the built-in editor
    bool search_archived;           // include archived chats in Search all chats (Ctrl+Shift+F)
    f32 font_size;
    f32 ui_zoom;                    // interface zoom (1 = 100 %), on top of the monitor's DPI scale
    // [Defaults]
    ModelDefault model_defaults[MSLOT_COUNT];
    // [Permission]
    u32 rule_count;
    char rules[CONFIG_RULE_MAX][CONFIG_RULE_LEN];
    // [McpServer]*
    u32 mcp_count;
    McpServerConf mcp[CONFIG_MCP_MAX];
    // [Window]
    bool has_placement, maximized;
    i32 win_x, win_y, win_w, win_h;
    // [EditorWindow]
    bool ed_has_placement, ed_maximized;
    i32 ed_x, ed_y, ed_w, ed_h;
};

void config_defaults(Config* c);
// Pure: applies ini text over `c` (call config_defaults first). Malformed values keep their current value.
void config_parse(Config* c, const char* text, u64 len);
// Pure: writes the whole config as ini text (CRLF).
void config_write(const Config* c, Vec<char>* out);

// Defaults + paths_ini_file() when it exists. False when the file is missing / unreadable or --ini none
// (the defaults are in `c` either way).
bool config_load(Config* c);
// Atomic save to paths_ini_file(). False (and nothing written) with --ini none.
bool config_save(const Config* c);

// Global saved instructions (instructions.md beside the ini), verbatim. Load returns a malloc'ed NUL-terminated
// buffer ("" when missing or --ini none; null only when out of memory); free with free().
char* config_instructions_load(u32* len);
bool config_instructions_save(const char* text, u32 len);
