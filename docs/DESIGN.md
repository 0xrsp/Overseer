# multi-acc-ade — Design

A lightweight native Windows **agentic development environment** in the spirit of Claude Code / OpenCode /
Antigravity: chat with a coding agent that reads, edits and runs things in a project, with an embedded browser the
agent can drive, and an **account manager** holding any number of Anthropic, OpenAI and Google accounts / API keys at
once — each session picks one, nothing is ever "logged in / out" app-wide.

Conventions (code style, library policy, build) follow `K:\source\peregrine-decomp` and `K:\source\sane-win-term` —
see [CLAUDE.md](../CLAUDE.md). What is left to do (and open questions) is in [PLAN.md](PLAN.md). Names: repo / data
folder `multi-acc-ade`, exe `ade.exe`. **Product name: Overseer** (decision 20): the build outputs `Overseer.exe` +
`Overseer.dll` and the user sees "Overseer"; code, targets, data / config folders, credential prefixes and this document keep
the `ade` / `multi-acc-ade` names (read "ade.exe" / "ade.dll" below as Overseer.exe / Overseer.dll).

## 1. Provider rules (read 2026-12-04) — why there are two kinds of backend

| Provider | API key in our own agent loop | Subscription plans |
|---|---|---|
| **Anthropic** | Allowed (Console key; Bedrock / Vertex / Foundry). | Claude.ai OAuth tokens in a third-party app are **forbidden** (Consumer Terms §3.7 + Claude Code legal page; enforced server-side since Jan 2026). Allowed: the **unmodified Claude Code binary** signed in with the user's own plan. OpenCode 2.2.3 (Oct 2026) drives the installed Claude Code through the Agent SDK; Anthropic has neither objected nor endorsed — grey zone, "not named either way". |
| **OpenAI** | Allowed. | **Supported**: Sign in with ChatGPT; open-source integrations (OpenCode, Pi, OpenClaw, T3) are listed by OpenAI. Driving the official Codex (`codex app-server`, `codex-acp`) is also fine. |
| **Google** | Allowed (AI Studio key, Vertex). | Antigravity / Gemini-CLI OAuth tokens in third-party code are **forbidden** (accounts were suspended). Since 2026-12-01 explicitly **allowed**: running the **unmodified Antigravity harness** via supported interfaces — "wrapping it with a third-party UI (e.g. via agent client protocol)", headless CLI, as a subagent, configured with MCP servers / skills / rules. Gemini CLI stopped serving AI Pro / Ultra on 2026-06-18. |

Hence:

1. **Native agent loop** (ours) over the provider HTTP APIs: API-key accounts for all three, and Sign in with ChatGPT
   for OpenAI plans (we are MIT open source → the OSS integration path).
2. **Harness backends** over **ACP** (Agent Client Protocol: JSON-RPC over stdio, used by Zed / JetBrains): the
   official agents run unmodified with their own credentials, we are the UI.
   - Claude Code via `claude-agent-acp` (Agent SDK adapter: on PATH, else Node runs the copy in npx's cache, §15 37)
   - Codex via `codex-acp` (or `codex app-server` directly)
   - Antigravity via `agy acp` (native)

   **Sign in with ChatGPT as built** (`acct/chatgpt*`, OpenAI's open-source token-sharing docs, read 2026-12-04):
   dynamic client registration on first sign-in (`client_id=dynamic_agent_client`, `agent_name_hint`, a per-install
   `ext_agent_host_id` in `chatgpt.ini`; the issued `oaiapp_…` client id is kept per account), PKCE + state + nonce
   in the system browser, loopback `http://127.0.0.1:1455/auth/callback` (port may vary), scopes incl.
   `chatgpt.tokens.use.direct` (plan usage is a separate consent the user can decline), ID token verified against
   the JWKS, 1 h access / 30 d rotating refresh tokens refreshed under a named mutex, sign-out revokes the refresh
   token. No user registration needed.

   A harness **account** is a config directory (`CLAUDE_CONFIG_DIR` — verified, `CODEX_HOME`); switching accounts =
   starting the harness with another directory. Exception, the **default-login account** (`AF_VENDOR_LOGIN`): one
   per harness, auto-added when its CLI is installed; it uses the vendor's default location in place (no
   `CLAUDE_CONFIG_DIR` / `CODEX_HOME`), so it is exactly the user's terminal login and stays in sync with it. We
   never copy a vendor's credential files: Anthropic's and Antigravity's terms forbid it, and a copied rotating
   refresh token is invalidated as soon as either copy refreshes. **Antigravity on Windows** keeps one global login in Credential
   Manager (`gemini:antigravity`), so it is one account per Windows user unless a supported per-directory login turns
   up (PLAN.md Q3); copying its tokens around is what its terms forbid. Sign-in runs the vendor's own flow in an embedded terminal
   tab with that environment (the embedded Terminal panel). **The app never reads, stores or forwards those
   tokens.**

Not done, on purpose: direct Claude.ai or Antigravity / Gemini-CLI OAuth, spoofing a harness, automatic rotation
between *subscription* accounts on rate limits (fraud / circumvention clauses). Rotation across the user's own API
keys is an option.

## 2. Goals / non-goals

Goals
- Small native exe (< 6 MB without the browser runtime), first frame < 200 ms, 0 % CPU idle, the UI never waits on
  network, tools or child processes.
- Accounts manager: any number of accounts per provider; account + model + effort picked per session from the
  composer bar in one click; per-project defaults.
- Every model's real reasoning controls, driven by a capability table (§5), not hard-coded UI.
- Projects: folders + their sessions, instructions, defaults, MCP servers, permission rules.
- Saved instructions (global and per project, multi-line) delivered through each backend's proper channel (§7).
- Embedded browser panel (CEF, off-screen rendered into the ImGui UI) + a browser MCP the agent uses to check pages
  and the web UIs it builds (§8).
- An app pre-prompt telling the model where it runs and which tools / programs / skills it has (§7).
- Agent essentials: read / write / edit with diffs, glob, grep, shell (Git Bash over ConPTY), todo list, permission
  modes, checkpoints + rewind, compaction, token / context display, MCP client, Agent Skills, subagents.

Non-goals (for now): other OSes, cloud sync, multi-user, plugin marketplace, an editor (files / diffs are viewed;
editing is the agent's job or "open in editor"), voice, a shell sandbox.

## 3. Architecture

```
┌──────────────────────────── ade.exe (GUI, medium integrity) ─────────────────────────────┐
│ app/      custom ImGui shell: Projects | Sessions | Chat | Browser | Changes | Term      │
│ agent/    native loop: prompt assembly, tool table, permissions, compaction, checkpoints  │
│ llm/      neutral transcript + provider adapters (anthropic, openai, gemini, compat)      │
│ acp/      ACP client: harness sessions (claude-agent-acp, codex-acp, agy acp)             │
│ mcp/      MCP client (stdio, streamable HTTP) + our in-process servers (browser, ade)     │
│ browser/  CEF host (C API, off-screen, shared D3D11 texture) + CDP bridge                 │
│ acct/     accounts, Windows Credential Manager, harness config dirs, usage                │
│ project/  projects, sessions store (JSONL), instructions, skills discovery                │
│ net/      OAuth PKCE + loopback (Sign in with ChatGPT); HTTP / SSE / URL from libzcomms   │
│ shell/    terminal launch helpers; the terminal itself is sane-win-term's library         │
│ config/   config load / save; json, Vec, arena, ini, proc, pipes, ... from libzcomms      │
└───────┬────────────────┬───────────────────┬──────────────────┬───────────────────────────┘
        │ HTTPS (WinHTTP)│ stdio JSON-RPC     │ stdio / HTTP     │ ade.exe --type=… (sandboxed)
   provider APIs    harness processes     user MCP servers      (renderer, GPU, network)
                    (own config dir each)
   ade.exe --mcp-bridge <pipe>: stdio ↔ named-pipe relay so a harness without MCP-over-ACP still reaches our
   in-process MCP servers (peregrine's GUI MCP host pattern; pipe ACL'd to the user, server checks the client pid).
```

| Dir | Contents | Win32? | Tested by |
|---|---|---|---|
| `third_party/libzcomms` | shared code of the Win32 / ImGui apps (git submodule, decision 48): zc_core (types, `Vec<T>`, arena, strpool, utf8 ↔ utf16, timer, json), zc_text (ini, base64, FNV), zc_fs (file I/O, app folders), zc_os (child processes), zc_net (WinHTTP client, SSE, URL, JSON-RPC, MCP server core, pipe host / bridge), zc_ui (D3D device, wake-ups, window helpers, capture, clipboard, dialogs, fonts, colours) | yes | its own tests |
| `src/net` | OAuth PKCE + loopback listener (WinHTTP client, SSE, URL: `zc/http.h`, `zc/sse.h`, `zc/url.h`) | yes | tests |
| `src/llm` | `Transcript`, provider adapters (request writer + stream parser, pure), model capability table | no | golden request JSON, recorded SSE |
| `src/agent` | loop driver, tool table, permission engine, prompt assembly, compaction, checkpoints | yes | fake provider |
| `src/acp` | ACP client, `session/update` → transcript events, permission requests, fs / terminal callbacks | pipes | fake agent exe |
| `src/mcp` | MCP client, hub, gateway, our pipe hosts + `--mcp-bridge` (server core and pipes: `zc/mcp_server.h`, `zc/pipe.h`) | partly | tests |
| `src/browser` | CEF lifetime, browsers, OSR frames, input forwarding, CDP plumbing, AX snapshot builder | yes | live test (offscreen) |
| `src/acct` | account table, CredWrite / CredRead, harness dirs, usage counters | yes | tests (test target prefix) |
| `src/project` | projects, session store, instruction files, skills scan | yes | temp-dir tests |
| `src/shell` | terminal launch helpers (env extras, program command lines, code blocks typed by Run); the terminal is `third_party/sane-win-term` (decision 49) | no | tests |
| `src/config` | app config load / save (ini parser / writer: `zc/ini.h`) | parse: no | tests |
| `src/text` | markdown parser, syntax highlighter, line diff (all pure, used by the GUI) | no | tests |
| `src/app` | GUI only (not linked into tests) | yes | dev flags (§13) |

Targets: `ade_core` (static: everything but `app`), `ade` = **ade.dll** (all of `src/app`, exports `RunWinMain`),
`ade_exe` = **ade.exe** (CEF's prebuilt `bootstrap.exe` stamped with our manifest + version info by `ade-stamp`;
it loads `<its name>.dll` and calls `RunWinMain` in every process: GUI, `--mcp-bridge`, all CEF subprocesses),
`ade-tests` (links `ade_core` only, never CEF).

### HTTP (`zc/http.h` from libzcomms, as built)
`http_start` → handlers on WinHTTP / thread-pool threads, serialized per call, `on_done` exactly once and last
(also for bad URLs / refused connections). Idle timeout is our own per-call thread-pool timer reset on progress
(WinHTTP's receive timeout fires seconds late). Loopback hosts (localhost, `::1`, numeric `127.x.y.z`) bypass the
proxy. Request headers / bodies / token strings are wiped before free. Redirects: a call carrying credential
headers (`http_header_is_credential`: Authorization, Cookie, names with key / token / secret / auth / session /
password) fails instead of following a redirect to another site (other host, scheme or port; http → https on the
same host is fine), so keys never reach a third host; a legacy MCP session redirected across hosts fails too.
Provider error text shown to the user / saved in transcripts goes through `http_redact_secrets`. Ownership:
releasing inside `on_done` ends the caller's right to `http_cancel`.
OAuth: PKCE S256, state, authorize URL builder, loopback listener (127.0.0.1, single callback), token request.

### Threading
- The UI thread owns all tables. Workers post events into an MPSC queue and wake the UI with one coalesced
  `PostMessage(WM_APP_WAKE)`; idle = `MsgWaitForMultipleObjectsEx` (sane-win-term pattern).
- One **agent worker** per running session: builds the request, streams it (WinHTTP async → SSE parser →
  `StreamEvent`s), runs tools (read-only tools in parallel on the job pool), waits on an event when the policy says
  "ask". Cancel = flag + `WinHttpCloseHandle` + terminate the tool's job object.
- One reader thread per child process (harness, MCP server, shell). CEF runs its UI thread through
  `cef_do_message_loop_work` from our frame loop (`external_message_pump`), scheduled by `on_schedule_message_pump_work`.

## 4. Accounts (`src/acct`)

```cpp
enum Provider : u8 { PROV_ANTHROPIC, PROV_OPENAI, PROV_GOOGLE, PROV_COMPAT /* OpenAI-compatible base URL */ };
enum AcctKind : u8 {
    ACCT_API_KEY,          // native loop; key in Credential Manager
    ACCT_CHATGPT,          // native loop; Sign in with ChatGPT tokens in Credential Manager
    ACCT_HARNESS,          // ACP harness; own config dir; vendor-managed login
    ACCT_CLOUD,            // Bedrock / Vertex / Foundry (later)
};
struct Account {
    u32 id; u8 provider, kind, harness /* HARNESS_CLAUDE / CODEX / AGY */, flags;
    char label[64];        // "Work Max", "Personal key", ...
    char base_url[256];    // override (proxy, compat endpoint)
    char config_dir[512];  // ACCT_HARNESS: %LOCALAPPDATA%\multi-acc-ade\harness\<id>
    u32 color;             // chip color
    char model[96]; u8 effort;          // optional per-account defaults
    u64 created_ms, last_used_ms;
};
```
(As built: `src/acct/accounts.h`. Antigravity: at most one account, no config dir.)
`AF_VENDOR_LOGIN` harness accounts (`acct/harness_auto.*`, `app/harness_ui_auto.cpp`) are added on start and by
*Scan for agents*; `AutoAdded=` in `[Accounts]` keeps removed ones from coming back on start; their folder is never
deleted (`acct_owned_harness_dir`). Login status from the vendor's own command in the background (`claude auth
status --json`, `codex login status`; Antigravity: unknown) → Signed in as … / Not signed in / Unknown. *Sign in…*
runs `claude auth login` / `codex login` / `agy` in a terminal tab. Tests use `test_cred_prefix()`
(`multi-acc-ade-test/<pid>/`) so parallel runs never touch each other's secrets; a run deletes its own prefix at
exit and those of runs that have ended at start.
- Secrets only in Windows Credential Manager (`CredWriteW`, `CRED_TYPE_GENERIC`, target `multi-acc-ade/acct/<id>`),
  never in the ini or logs. Account export / import never includes secrets. Every read / write / delete holds the
  per-user mutex `Local\multi-acc-ade-credstore` (decision 81).
- Manager window: grouped by provider; add (paste key → checked with a models list call), rename, color, test,
  default, delete. Harness accounts: *Sign in…* (terminal tab running the vendor login with the account's config dir),
  *Status* (ACP auth status), *Open config folder*.
- Composer bar: `[account ▾][model ▾][effort ▾][mode ▾]`. Same provider → switch freely; other provider → transcript
  converted (§6) with a notice part.
- Usage: tokens + cost per account / day (`usage.ini`; harness turns booked once per turn from the prompt
  response's usage + cost delta); API rate-limit headers per account (`ratelimit_get`). Plan usage of harness
  accounts in `acct/plan_usage` (in memory): `usage_update._meta["_claude/rateLimit"]` (SDKRateLimitInfo: status,
  rateLimitType, utilization, resetsAt) during turns, and Claude Code's local `/usage` on demand
  (`agent/harness_usage.cpp`: short-lived agent in `<data>\harness-usage`, `session/set_title` first so the adapter
  generates no title with a model, `/usage`, `session/delete`; markdown parsed by `plan_parse_usage_text`) — on
  opening the account / Refresh / ≤ every 10 min while a session of the account is open; never automatic with
  `--ini none`. Codex / Antigravity: "usage not reported". Shown in the account rows + detail pane, the account
  dropdown hints, the closed account chip (`<label>  5h ◔  week ◔`: fill rings, the numbers and resets in its tooltip), a context ring (`ctx ◔`) after the mode chip
  (tooltip: context, plan windows with resets, session tokens, rate limits), a status line above the composer for
  API accounts only (`45/50 req · in / out`), and message footers (`<model name> · <effort> · in / out · time`;
  `Msg.effort`, JSONL `"effort"`). Cost is still recorded (`usage.ini`) but never shown (decision 73).

## 5. Models and effort (`src/llm/models.*`)

Compiled-in capability table, refreshed from the providers' model list endpoints and merged by id; unknown new
models get conservative defaults and appear immediately.

```cpp
enum Effort : u8 { EFF_NONE, EFF_MINIMAL, EFF_LOW, EFF_MEDIUM, EFF_HIGH, EFF_XHIGH, EFF_MAX };
struct ModelCaps {
    char id[64], name[64]; u8 provider;
    u32 context, max_output;
    u8  effort_mask, effort_default;   // bit per Effort
    u8  effort_kind;                   // ANTHROPIC_EFFORT / OPENAI_REASONING / GEMINI_LEVEL / GEMINI_BUDGET
    u16 flags;                         // images, pdf, native web search, pro mode, apply_patch-trained, ...
    f32 price_in, price_out, price_cache_read, price_cache_write;   // per Mtok, cost display only
};
```
As documented today: Anthropic `output_config.effort` low / medium / high / xhigh / max per model (Opus 5.5 default
medium, adaptive thinking always on, `thinking.disabled` → 400; Sonnet 5.5 lowest is `between_tools`); OpenAI
Responses `reasoning.effort` none … max per model (+ standard / pro reasoning mode); Gemini `thinking_level` minimal …
xhigh per model (`thinking_budget` only on 2.5 Flash-Lite; elsewhere it maps to the nearest level with a warning and
fails only together with `thinkingLevel`). Max-output defaults follow the docs (effort counts
thinking against `max_tokens`). Harness backends report their models / efforts through ACP session config options;
the same dropdowns are filled from those.

Defaults as built (decision 23): every session always has a concrete model + effort; no menu offers "Default".
Settings → Models (`[Defaults]` in the ini, `Config.model_defaults`, `settings_ui_models.cpp`) holds one model +
effort per slot: Anthropic `claude-opus-5-5` / high, OpenAI the table's first current model / medium, Google
`gemini-4-neon` / high, Claude Code `opus` (its alias for Opus 5.5) / high, Codex and Antigravity "the agent's
current model" / medium and high. Resolution (`state_account_defaults`, `state_settings_resolve`): project
defaults → the account's own model / effort → its slot → the first model the account offers; the effort is clamped
to the model's levels (EFF_DEFAULT stays only for models without reasoning control). New sessions, account switches,
`/model` / `/effort` and the composer (which also fills sessions saved at "default") all go through it. The harness
catalog leaves out Claude Code's `default` model value. Old ini files: `[General] DefaultModel / DefaultEffort` move
into their provider's slot when there is no `[Defaults]` section.

## 6. Native agent loop (`src/llm`, `src/agent`)

Neutral transcript (flat tables, string pool), persisted as append-only JSONL:
```cpp
enum PartKind : u8 { PART_TEXT, PART_THINKING, PART_TOOL_CALL, PART_TOOL_RESULT, PART_IMAGE, PART_FILE, PART_NOTICE };
struct Msg  { u8 role, provider; u32 account; u32 first_part, part_count; u64 time; Usage usage; };
struct Part { u8 kind, flags; u32 text, text_len;           // strpool
              u32 call_id, tool_name, args_json;            // tool call / result
              u32 opaque, opaque_len; };                    // thinking signature / encrypted reasoning / thought_signature
```
- Adapters: static rows `{provider, build_request, parse_event, list_models, auth_headers}`, all pure:
  - **Anthropic Messages**: SSE, `cache_control` breakpoints (system, tools, last turns), effort, server tools
    `web_search` / `web_fetch`, images + PDFs.
  - **OpenAI Responses**: SSE, `instructions`, `reasoning {effort, summary}`, encrypted reasoning replayed
    (`store:false` + `include: reasoning.encrypted_content`), `prompt_cache_key`, native `web_search`, `apply_patch`
    for models trained on it. ACCT_CHATGPT uses a variant (`llm/openai_chatgpt.*`, returned by `account_auth`):
    the public `https://api.openai.com/v1/responses` with the plan's bearer token (OpenAI's docs forbid ChatGPT
    `backend-api` endpoints), `store:false`, `stream:true`, no `max_output_tokens` / `temperature` /
    `previous_response_id` / system-role items, function tools grouped in the namespace `ade`.
  - **Gemini**: `streamGenerateContent?alt=sse` (decision 13), `system_instruction`, `thinkingLevel` /
    `thinkingBudget`, `thoughtSignature` replayed per part (a signed part always stays its own part; foreign tool
    calls get the documented `skip_thought_signature_validator` placeholder), `google_search`, tool schemas via
    `parametersJsonSchema` (full JSON Schema). Gemini 4 output over 64K needs continuation tokens (not yet).
    Vertex AI uses the same adapter (decision 32): the adapter's `resolve_base` picks the path prefix from the base
    URL host.
  - OpenAI system prompt goes in a leading **developer message**, not `instructions` (GPT-6.2+ places
    `instructions` after the input, uncached); assistant `phase` kept in the text part's opaque.
  - **OpenAI-compatible** (Ollama, LM Studio, OpenRouter, ...): chat completions, cheap to add.
- Provider switch mid-session: other providers' opaque blobs are dropped, thinking omitted, tool calls / results
  re-keyed, a notice part marks the switch.
- Tools (one table: name, JSON schema, flags READONLY / WRITES / EXEC / NETWORK, handler): `read` (ranges, images,
  PDFs), `write`, `edit` (exact replace, multi-edit), `apply_patch` (GPT), `glob`, `grep` (bundled rg), `list`,
  `shell` (Git Bash over ConPTY; timeout; background jobs with output tail), `todo`, `ask_user`, `task` (subagent with
  its own transcript / account / model, returns a summary), `web_fetch` (WinHTTP + HTML → markdown), provider-native
  web search, `browser_*` (§8), MCP tools (§9), `skill` (§10).
- Permission modes: **Plan** (read-only), **Ask** (writes / exec ask), **Auto-edit** (edits free, exec asks),
  **Full**. Rules `allow | ask | deny` by tool + pattern (`shell: git status*`, `write: src/**`), global and per
  project (Settings → Permissions; the prompt itself only allows or denies, decision 30). Paths outside the
  project folders always ask. The mode is read per tool call, so switching it applies mid-turn.
- Loop as built (`src/agent/session.cpp`, `loop*.cpp`): one worker per running session drains queued messages
  then exits; it alone writes the transcript (exclusive SRWLOCK); the UI reads under `sess_lock_read` and must
  never call a `sess_*` action while holding it (SRW locks aren't recursive). Wake ≤ 60 Hz with a trailing wake.
  `sess_stop` doesn't join: the UI waits for SS_IDLE / SS_ERROR. Queued items carry ids: `sess_queued` lists the
  waiting messages / compactions, `sess_unqueue` drops one, `sess_send_now` moves one to the front and stops the
  running turn like `sess_stop` but keeps the rest of the queue. The system prompt is saved to
  `checkpoints/<session>/prompt.txt` so a reopened session sends the identical prompt. Checkpoint turn of a tool
  batch = user messages so far + 1 (recomputed, survives reopen). Retries: 1–16 s backoff + jitter, 5 tries,
  `Retry-After` honored. Read-only tool calls run on ≤ 4 threads. Replay: `replay:<dir>` base URLs or
  `--fake-provider <dir>` (`agent_set_replay_dir`) feed `<dir>\<n>.sse` per request; the adapter is picked from
  the recording's format. Recordings for GUI checks: `tests/data/loop/replay/`.
- Loop extensions as built: `sess_retry` (drops the failed partial reply, no duplicate user message),
  `sess_rewind_preview`, rate-limit headers (Anthropic / OpenAI / compat + retry-after) into `SessStatus.limits` and a
  per-account table, `SessStatus.tr_gen` bumped when the transcript is replaced / cut. **Compaction**: > 85 % of the
  context or `/compact [focus]`; the session file is rewritten to start with one user message (a `compaction`
  notice + "[Summary of the earlier conversation]"), the old file archived as
  `checkpoints\<session>\pre-compact-<n>.jsonl`; the marker keeps the summarized user-message count so checkpoint
  turns keep increasing, and the todos. **Subagents**: `task` tool — inner loop on the same account (or a given
  model), same tools minus `task`, ≤ 4 in parallel (decision 39), permission asks / questions surface on the parent, writes in
  the parent's checkpoints, usage added to the parent; `sess_subagents` lists the running ones (registered on the
  parent, their own transcript and lock) and the finished ones (transcript moved onto the parent in the same lock
  step that unregisters the child, kept for this run of the app); `sess_subagent_lock` read-locks one for drawing
  (lock order parent → child; a child never takes its parent's lock while holding its own) (decision 55). Slash commands `/compact /clear /account /model /effort /mode /retry /rewind /watch /fix /review` with autocomplete of
  the name and then the argument (decision 50).
  Skill folders are extra read-only roots. 401 before streaming → one `account_auth_unauthorized` + resend. MCP hub
  tools: one snapshot per session from its first send, appended after the native tools, permission summary
  "mcp: <server> · <tool>". Replay: compaction / subagent requests read `<dir>\compact\` / `<dir>\task\`.
- Harness sessions as built (`agent/harness*`, `acct/harness_detect`): launch `claude-agent-acp` (PATH / beside
  `claude`, else `npx -y @agentclientprotocol/claude-agent-acp`; `CLAUDE_CODE_EXECUTABLE` only for claude ≥ 2.1.328),
  `codex-acp` (else npx; once cached, Node on npx's copy; `CODEX_PATH` when `codex.exe` exists), `agy acp`; one ACP
  session per app session (its agent ended after 30 idle minutes or once archived, §15 37), id
  kept in `checkpoints\<session>\harness.txt` (session/load after a restart, else a recap). Instructions are
  appended, never replacing: ACP `systemPrompt` (append) when advertised, else Claude `_meta.systemPrompt.append`,
  Codex `CODEX_CONFIG={"developer_instructions":…}`, Antigravity an `<instructions>` block in the first prompt; only
  instruction files the harness doesn't read itself. Tool calls → display-only parts (`PF_SERVER_TOOL`,
  `PROV_HARNESS`): call and result in the same assistant message, paired by id (`llm/tool_pair.h`) into one chat
  row; the result block stays open until `tool_call_update` reports completed / failed (spinner until then, output so
  far shown; still open at a cancel → committed `PF_PARTIAL`, drawn unfinished), plan → todos, files the agent
  announces are checkpointed before the write. Models / efforts /
  modes the agent advertises are cached per account (`harness_models.tsv`) and fill the composer. No automatic
  `authenticate`: an agent that needs a login fails with "Sign in … first". `/compact` / retry not available.
  Settings → agent (`hconn_plan_changes` / `hconn_apply_changes`): model first, re-planned after each change;
  "Default" sends the agent's own `default` value so an earlier level is cleared (Claude Code then decides: remote
  per-model setting → org default → model default → high; the model isn't told its level); applied at turn start
  and right after a pick while the agent is idle (`PM_SETTINGS` worker item, no turn); the agent's answers are the
  truth; a refused change → a notice. The composer offers the concrete levels the agent advertises (no "Default"
  item since decision 23: sessions start at the Settings → Models level). Probe 2026-12-04 (claude-agent-acp 0.114.0): `effort` config option,
  values default/low/medium/high/xhigh/max; set high → currentValue high.
- As built (`src/agent/`): tools register with `TOOL_REGISTER`; `tools_specs` is sorted by name (stable prefix
  for caching). `ToolCtx.allow_outside` must be set by the loop when the user approved an outside-the-roots call
  (or mode Full); tools refuse such paths otherwise. Shell: the command reaches Git Bash through an environment
  variable (`bash -c 'eval "$ADE_SHELL_COMMAND"'`) so no quoting can alter it; `cmd.exe /c` fallback when Git Bash
  is missing; pipes now, ConPTY later. Rule text: `<allow|ask|deny> <tool> [pattern]`, `edit` covers every writing
  tool and `read` every read-only path tool; a compound shell command (`&&`, `|`, `;`) is allowed only when every
  part matches an allow rule and it has no `$( )` / backticks, and denied when any part matches a deny rule.
- Background shells as built (`agent/bgjobs.*`, decision 33): `shell` with `run_in_background` puts the job in the
  session's table (16 slots, one lock shared by the worker, the UI and the thread pool): full command, description,
  folder, start / end times, exit code and the last 512 KB of raw output for the UI (the agent's `shell_output`
  keeps reading its own head + tail capture). A `RegisterWaitForSingleObject` wait notices the exit (leftover
  processes of the tree are ended, as for a foreground shell). Endings the agent hasn't seen (it didn't read them
  with `shell_output` / `shell_kill`) become one report ("[Background task update from the app …]": how it ended,
  the command, the last 20 lines) in a `PF_APP_NOTE` text part: after the next tool results mid-turn, in the next
  user message, or, when the session is idle, in a turn of its own (`PM_NOTIFY` queue item, reusing the last
  turn's context; nothing happens if the agent already knows). A job the user stops is reported at the next turn
  but starts none. The tool descriptions and the preamble tell the agent it is notified, so it doesn't poll. Jobs
  die with their session; subagents' jobs stay private to the subagent (no UI, no reports).
  Links (decision 43): a path inside a root by name is resolved through the file system (`fs_confine`: junctions,
  symlinks, 8.3 short names, case) before rules are matched; one that leads out asks (full mode: runs), and the
  tools refuse it unless approved. Allow rules don't cover a command part that redirects output into a file
  (`2>&1`, `>/dev/null` are fine); bash `$'…'` quotes are parsed, and without Git Bash commands are split by cmd's
  rules (`^`, `"`, `%VAR%`). Writes to `.git`, `.ade`, `.claude`, `.codex`, `.gemini`, `.vscode` and `.mcp.json`
  below a root ask in auto-edit too (they run code later). Deny / ask rules on read paths also hide entries from
  grep / glob / list walks of a parent folder (grep then uses the built-in search instead of ripgrep).
- Titles as built (`agent/title*`, decision 34): the first `sess_send` of an untitled session sets the title at
  once (the prompt's first line, else the first attachment's name) and, with `TurnContext.ai_title` (Settings →
  General "Name chats with AI", `[General] AiTitles`, on by default), starts one background job: API key / ChatGPT
  accounts send one small request on the session's account with the provider's fast model (`title_model`: Haiku
  5.5 / GPT-5.4 mini / Gemini 3.5 Flash-Lite, thinking off; on failure the session's own model), booked to the
  session's usage; Claude Code accounts run the user's `claude -p --model haiku` (no tools, hooks, MCP or saved
  session; the account's config dir; `<data>\harness-title`; prompt on stdin); Codex accounts run `codex exec
  --skip-git-repo-check --ephemeral --sandbox read-only` with `gpt-5.4-mini` (`model_reasoning_effort` per
  `model_effort`, else the session's model / default, `CODEX_HOME`, prompt on stdin, answer from `-o` file);
  Antigravity accounts run `agy --sandbox --model gemini-4-hydrogen --effort low --disable-slash-commands
  --output-format text --print=...` (else the session's model / default). The answer is cleaned (`title_clean`:
  first line, labels / quotes / trailing period off, ≤ 60
  chars) and replaces the title only while it is still the provisional one (a rename wins). `sess_close` stops and
  joins the job. Replay: `<dir>\title\1.sse`.
- Pull request CI as built (`agent/prwatch*`, decision 52): after every turn the worker scans the turn's tool
  calls (`prwatch_scan`: a call whose name or arguments run `gh pr create`, or a `create_pull_request` tool, and
  whose result names `https://github.com/<owner>/<repo>/pull/<n>` (github.com only: gh would send an enterprise
  token to any other host a tool's output names); own loop and harness rows alike) and, with
  `TurnContext.watch_ci` (Settings → General, `[General] WatchPrCi`, on by default), the session watches the pull
  request (≤ 4 per session, in memory: gone with the session or an app restart). A thread-pool timer per session runs
  `gh pr view <url> --json state,headRefOid,statusCheckRollup` (`gh.exe` found the system way, no repository folder,
  30 s timeout, no prompts): 15 s while no checks exist (none after 10 min → "no CI checks"), 20 s while they run
  (60 s after 15 min; given up after 6 h), 60 s for an hour after a result (a new head commit = the agent pushed →
  watched from the start), then paused until a turn runs `git push`; 5 gh failures in a row stop it; merged / closed
  ends it. When every check of the head commit has finished, the result goes to the agent once per commit like a
  background shell report (`PF_APP_NOTE` "[CI update from the app …]": a `PM_NOTIFY` turn when idle, else with the
  next user message; harness sessions too, as a prompt of their own): passed → ask whether to merge; failed → the
  failed checks with links and `gh pr checks` / `gh run view --log-failed`, then ask whether to fix — or, when the
  user chose auto-fix for that pull request, fix, commit and push without asking (pushing allowed for this), at most
  `PR_AUTO_ROUNDS` (3) rounds in a row before asking again. The permission mode still applies to the fix's tools.
  `/watch [pr] <URL | owner/repo#12 | 12>` (alias `/fix`; `sess_pr_watch`, any setting) watches a pull request the user names: a bare
  number is resolved by gh in the project folder (`gh pr view 12 --json url,...` there reads its git remote; the
  URL gh reports must be on github.com), the report adds that the agent didn't open it (check out its branch
  first), and the command's TurnContext is kept (`notify_ctx`) so the report turn can run in a session that has
  had no turn since it was opened. `/review [pr] <URL | owner/repo#12 | 12> [focus]` (decision 63;
  `prwatch_parse_review` + `prwatch_review_prompt` + `sess_pr_review`) sends a structured turn telling the agent to
  inspect the pull request (`gh pr view` / `gh pr diff` / inline review comments) and surrounding code, check out its
  branch in a worktree, automatically fix all valid findings, verify with build/tests, commit and push to the PR branch
  (without merging); once the review turn finishes normally, `loop_watch_prs` automatically starts watching that PR's
  CI (`PendingMsg.watch_after`).
- Checkpoints: index lines `w <turn> <sha|-> <path>` / `r <turn>`, blobs written before their index line. Before a turn's first write to a file, its old content goes to
  `%LOCALAPPDATA%\multi-acc-ade\checkpoints\<session>`; **Rewind** restores files and truncates the transcript. Shell
  side effects aren't undoable (said in the UI).
- Compaction at ~85 % of the context window or `/compact`: older turns summarized (same or cheaper model) into one
  part; the full history stays on disk for viewing.

## 7. Prompt assembly: app pre-prompt + saved instructions

Order (stable prefix first, for prompt caching):
1. **App preamble** (versioned, overridable in settings), draft below.
2. **Environment**: date, OS build, shell, project folders, git branch / status summary, bundled programs found.
   In a git project (setting on by default, Settings → Instructions, per project in its settings) a **Worktrees**
   rule follows (decision 27, `project/worktrees.*`): code changes go in `<project>/.overseer/worktrees/<name>` on a
   new branch cut from the first of `dev` / `main` / `master` that exists (else the current branch); `.overseer/`
   goes into `info/exclude`. Harnesses get the same rule in their appended instructions; subagents are told to use
   the worktree they are given and never create one. **Clean up project worktrees** (decisions 69, 76,
   `project/worktrees_clean.cpp`, `project/worktrees_files.cpp`, `app/worktree_clean_ui.*`; Projects header broom
   button, File menu, project context menu, Settings → Instructions) scans added projects off the UI thread for
   unlocked linked worktrees that have no uncommitted changes, no unpushed commits, and no activity for ≥ 24 hours,
   lists them in a window to pick from, and deletes the picked ones with progress.
   Then the **Suggested replies** rule (decision 45, `text/suggest.*`; harnesses get it too, after Commits).
3. **Skills index**: one line per skill (name + description; bodies on demand).
4. **Global saved instructions**.
5. **Project instructions**: the project's saved text, then its instructions file's text if one is set ("From a
   file" in Project settings: absolute or relative to the main folder, re-read every turn so edits reach running
   sessions as the changed-instructions note, a line saying so when it can't be read, never a network path;
   `prompt_project_instructions` in `state_turn_context`, so harness chats get it too) + every instruction file
   found in the project root:
   `AGENTS.md`, `CLAUDE.md`, `GEMINI.md` (all read by default, each can be turned off per project; identical files
   are included once; nested ones are added when the agent works in that folder).

| Backend | Channel |
|---|---|
| Anthropic | `system` blocks: preamble+env+skills (cached), then instructions |
| OpenAI Responses | `instructions` on every request (not carried by `previous_response_id`) |
| Gemini | `system_instruction` |
| Claude Code (ACP) | append through `_meta.systemPrompt` (append form) on `session/new` |
| Codex (ACP) | `developer_instructions` via session config / `CODEX_CONFIG`; its AGENTS.md handling stays |
| Antigravity (ACP) | its rules / prompt-extension mechanism (to verify), else context in the first message |

Harnesses get **appended** instructions only; replacing their system prompts would make them modified harnesses.

**Instructions changed mid-session** (decision 57, `agent/loop_prompt.cpp`): the system prompt stays frozen, so
when the rebuilt instructions part (4 + 5) differs from what the agent has, the next user message gets a note
("[Note from the app: … instructions changed …]" + the whole new text) as a `PF_APP_NOTE` part: sent like any
text, drawn as one foldable row ("Instructions changed"). What the agent has: native sessions — the transcript's
newest note, else the frozen prompt (so reopen, retry and compaction need no state; compaction leaves notes out of
its input and the next message carries them again); harness sessions — what the running agent started with or was
last told. A harness agent started for the turn gets no note: it receives the current instructions (systemPrompt /
`_meta` / CODEX_CONFIG; an Antigravity session that is loaded gets the `<instructions>` block again), and recaps
leave notes out.

Draft preamble (short; tuned with evals later):
```
You are running inside multi-acc-ade, a native Windows desktop app for software development. The user sees your
messages, tool calls and file diffs in a GUI, not a terminal.
- OS: Windows 11. The shell tool runs Git Bash: use POSIX syntax and forward-slash paths (C:/x or /c/x); native
  Windows programs work from it. Bundled on PATH: rg, fd, jq, python.
- Throwaway scripts: one-liners in bash / sed / awk; anything longer in python with its standard library only.
  Don't create package.json / venvs for scratch work.
- The browser panel is shared with the user. Use the browser_* tools to open and check pages and the web UIs you build
  (local dev servers included); read pages with browser_snapshot, use screenshots for visual checks.
- Ask the user with ask_user when a decision is theirs; otherwise keep going until the task is done.
- File edits are checkpointed and can be rewound by the user; shell side effects cannot.
- Project instructions and the user's saved instructions follow and take precedence over this.
```

## 8. Browser: CEF off-screen + browser MCP (`src/browser`)

As built (CEF 158, `src/app/cef_*`, `browser_panel*`, pure helpers in `src/browser`): shared-texture OSR (software
fallback), CEF work pumped through a hidden window + a 30 Hz busy / 2 Hz idle timer (< 1 % CPU idle), `libcef.dll`
delay-loaded (missing runtime → "Browser unavailable"), per-project request contexts (wait for "context ready"
before creating a tab), hardening switches (no extensions, no background Chrome traffic; only WPAD lookups seen).
**Sandbox: ON** (decision 17) — ade.exe is CEF's bootstrap; `RunWinMain` (`app/cef_main.cpp`) sends `--type=`
processes to `cef_execute_process`, everything else to `app_main`. Verified 2026-12-04: renderers and the storage
service run at Untrusted integrity with restricted tokens in jobs, GPU at Low (also `chrome://sandbox`); the
network service is unsandboxed (Chromium's default). Every DLL but kernel32 is delay-loaded (checked after link);
missing `libcef.dll` → the app starts, panel shows the missing file; missing `chrome_elf.dll` → Windows loader
error; missing `ade.dll` → the bootstrap exits with one stderr line. libcef must match the bootstrap's build. The
build grants the build folder the read ACL the network-service sandbox needs (an installer must do the same; a
portable zip loses it). Signing: ade.exe, chrome_elf.dll and ade.dll must be all unsigned (dev) or all signed with
the same certificate (release). The bootstrap makes the exe folder the current directory: pass absolute paths in dev
flags. CDP `Log` domain enabled; failed navigations report the attempted URL + `load_error`. API `app/cef_browser.h`: tabs, `cdp_call` (UI
thread), `cdp_call_sync` (any thread; never deadlocks inside CEF callbacks), per-tab 512-entry event rings,
`browser_run_on_ui`. `src/browser`: `ax_snapshot_build` (`[ref=eN]`, N = backendDOMNodeId), `url_normalize_input`.
Dev variables: `ADE_BROWSER_URL`, `ADE_BROWSER_CHECK=<dir>`, `ADE_BROWSER_SELECT`, `ADE_BROWSER_INPUT`,
`ADE_BROWSER_RESIZE=WxH`, `ADE_BROWSER_SOFTWARE`, `ADE_BROWSER_OFF`, `ADE_BROWSER_NETLOG`, `ADE_BROWSER_TRACE`.
Not yet: IME composition, drag & drop, downloads, page theme following the app theme.

Browser MCP as built (`app/browser_mcp*`, pure parts in `src/browser`): rows of the app's in-process MCP server
**`ade`** (§9; they join it only when the browser started), so models see `mcp__ade__browser_*`: `tabs`, `navigate`,
`back`, `forward`, `reload`, `snapshot`, `click`, `type`, `press`, `hover`, `select`, `drag`, `wait`, `screenshot`,
`console`, `network`, `eval`, `resize`. Refs are re-validated before every element action (bfcache restores made
old refs click stale coordinates); dialogs opened by an action are accepted and reported; console replays after a
bfcache restore are filtered; calls are serialized (one `browser_wait` ≤ 30 s holds others). The same core is
served on a pipe and offered to harness sessions as a stdio MCP server `ade.exe --mcp-bridge <pipe>`
(`harness_set_local_mcp`). Default permission rules: `allow mcp__ade__browser_*`, `ask mcp__ade__browser_eval`
(a saved `[Permission]` section replaces the defaults). Dev: `ADE_BROWSER_MCP_SCRIPT=<file>` /
`ADE_BROWSER_MCP_OUT=<file>` run a list of tool calls at start (a script needs a `caller active` line, or its
`file://` pages inside that session's folders).
Access (decision 43): `delegate_url_allowed` — web pages always; `file:` only inside the caller's folders (links
followed), `view-source:` by its inner URL, browser-internal schemes only in full mode. Every tab carries an access
level (`browser_tab_set_access`): agent tabs start limited to web pages, get the caller's access before a navigate,
popups inherit the opener's; `on_before_browse` cancels anything else in every frame and on redirects (the user's
own navigations in the panel stay free). Agents open tabs in their own project's profile and see / use only that
profile's tabs; the current tab is kept per caller token (unknown callers: one shared, for the dev runner).

- **CEF binary distribution** (minimal, x64, Release), pinned version + SHA-256, fetched by `tools/cef_setup.ps1` into
  `third_party/cef/` (git-ignored: ~250 MB unpacked). Only the **C API** (`include/capi`) is used — no
  `libcef_dll_wrapper` (C++ virtuals). Handlers are our structs embedding the `cef_*_handler_t` base with manual
  ref counts (helper macros in `app/cef_ref.h`).
- One exe (`ade.exe`) for every CEF subprocess; multi-threaded message loop off, external message pump.
- **Rendering**: `windowless_rendering_enabled` + `shared_texture_enabled` → `on_accelerated_paint` gives a shared
  D3D11 texture handle → `ID3D11Device1::OpenSharedResource1` → `ImGui::Image` in a normal panel. So popups,
  tabs and overlays all work. Software `on_paint` fallback.
- Input: mouse / wheel / keys / IME from the ImGui panel to `send_mouse_*` / `send_key_event`; cursor changes from
  `on_cursor_change`; `<select>` popups via `on_popup_show / on_popup_size`; DPI via `get_screen_info`; file dialogs
  native; downloads to a per-project folder.
- **Agent control** over in-process CDP: `send_dev_tools_message` + a devtools message observer.
- Per-project `cache_path` (cookies / storage isolated from the user's own browser), "clear profile".
- Agent tabs marked "agent"; the user can take over any time; the agent sees a notice when the user navigated.

Browser MCP tools (Playwright-MCP-like, over CDP): `browser_tabs` (list / new / close / select), `browser_navigate`,
`browser_back / forward / reload`, `browser_snapshot` (AX tree via `Accessibility.getFullAXTree` → compact text with
element refs), `browser_click / type / press / hover / select / drag` (by ref), `browser_wait` (text / selector /
network idle), `browser_screenshot` (viewport / element → image part), `browser_console` (logs + errors since last
call), `browser_network` (requests, statuses, failures), `browser_eval` (JS; asks in Ask mode), `browser_resize`.
Served in-process to the native loop; to harnesses through MCP-over-ACP (both adapters support it) or
`--mcp-bridge`.

## 9. MCP client (`src/mcp`)

As built: the current MCP revision is **2026-07-28** (stateless: no `initialize`, no `Mcp-Session-Id`; every
request carries `_meta`; servers answer `server/discover`; list changes via `subscriptions/listen`). The client
speaks both eras: stdio probes `server/discover` (5 s) then falls back to `initialize` (2025-11-25 down to
2024-11-05); HTTP tries the new protocol and falls back on a 4xx without a new-protocol error (legacy sessions:
`Mcp-Session-Id`, optional GET stream, DELETE on close). The server core speaks both. Hub (`mcp/hub.h`): one per
process, tool snapshots sorted by name (`mcp__<server>__<tool>` cleaned to `[A-Za-z0-9_-]`, ≤ 64 chars with a hash
suffix) — a session keeps one snapshot so its tool list stays stable. In-process servers: `mcp_hub_add_local`;
they win name clashes, and a configured server whose tools would be named `mcp__ade__…` / `mcp__peregrine__…` (any
case) is refused, so it can't borrow the default allow rules of ours. Pipe host: random 128-bit name, current-user
ACL plus an integrity label at the app's own level (lower levels can't open it), no client-pid check;
`ade.exe --mcp-bridge <pipe>` relays. `.cmd` / `.bat` commands (`npx`, `uvx`) run through `cmd.exe /d /s /c`, their
arguments quoted for cmd (`cmdline_arg_cmd`; arguments with `"` `%` `!` or line breaks are refused). Child processes
(decision 43): a bare `.exe` name is resolved without the current folder (app folder, System32, Windows, absolute
PATH entries) and every child gets `NoDefaultCurrentDirectoryInExePath=1`, so a `git.exe` / `node.exe` planted in a
project folder never runs; npx-launched harness adapters and the npx / version probes run in `<data>\harness-npx`,
not the project (its `node_modules` / `.npmrc` would pick the package). Not yet: progress notifications,
elicitation in the new protocol, HTTP headers in `McpServerConf`, OAuth. ACP client (`src/acp`): v1 only, fs
read / write served inside the session roots (writes refused while the chat is in plan mode: `AcpEvents.may_write`), terminal methods not offered; system prompt via
`AcpSessionParams.system_prompt` when the agent advertises it, else `meta_json`.
- Transports: stdio (child in a job object) and streamable HTTP (+ legacy SSE); OAuth for remote servers later.
- Config: global + per project; import from `.mcp.json` / Claude / Codex configs found in the project.
- Tool names `mcp__<server>__<tool>`; schemas converted per provider.
- Our server: **`ade`** (`app/ade_mcp*`), one core assembled from self-registering tool tables (`ADE_MCP_TOOLS`):
  the browser tools (§8) and the app tools below; registered with the hub on the first frame and served on the pipe
  for harnesses. Two cores share the tables: the pipe serves every tool, the hub (native loop) leaves out tables
  flagged `ADE_TOOLS_HARNESS_ONLY` (`ask_user`: the native loop has its own). Tool schemas stay inside what every
  harness forwards: no empty enum values (Antigravity passes them to Gemini's OpenAPI-style `parameters`, which
  rejects the whole request), "default" stands for "follow the global setting".
- **App tools** (agents managing the app, decision 25): `chat_list`, `chat_new` (start another agent on a task in
  a new background tab: any account / model incl. harnesses, project or chat; `wait` returns its reply), `chat_send`
  (queued while running; answers a pending ask_user question; never a permission request), `chat_wait` (until done
  or waiting for the user; `any` / all; ≤ 600 s, returns early with the state), `chat_read` (state + excerpt,
  `agent/delegate.h`), `chat_stop`, `chat_update` (title, pin / archive, open / close tab, move to another project or
  `chats` (decision 53), account / model / effort / mode), `project_list` / `project_create` / `project_update`,
  `settings_get` (settings, accounts without secrets, an account's models) / `settings_set` (theme, zoom, font, new-chat defaults, model defaults per slot, instruction
  file toggles, global instructions). Not reachable: permission rules, MCP servers, the agent shell, accounts /
  secrets, the preamble.
  Added with decision 56 (everything else the GUI does for a chat / project):
  - Chat lifecycle (`ade_mcp_chats_admin.cpp`): `chat_delete` (as the sidebar's Delete…, `prj_delete_session`),
    `chat_rewind` (`message` = prompts back from the newest, `preview`), `chat_retry`, `chat_compact`, `chat_queue`
    (list / remove / send_now) and `chat_tasks` (background shells: list / output tail / stop). Retry and compact
    are refused for harness chats. Background tasks live in our loop only, so a harness chat has none.
  - Attachments and reading: `attachments` (≤ 16 absolute paths) on `chat_new` / `chat_send`, loaded on the worker
    like the composer's (`chat_att_load`). `chat_read` adds usage / context, todos, queued prompts, a long
    pending question and background shells (`details`, ≤ half of `max_chars`). `chat_list` takes a `query`
    (the sidebar search's match).
  - Changes and UI (`ade_mcp_ui.cpp`, pure helpers `text/ade_show.*`): `chat_changes` (read-only: list / unified
    diff), `chat_changes_revert` (`MCP_TOOL_EDITS`), `chat_changes_show` (Changes panel on that chat / file),
    `open_file`, `notify` (toast "<chat title>: text" ≤ 200 B, `attention` flashes the taskbar, 1 per 5 s per caller)
    and `panel_show` (browser / changes / terminal). Each `chat` defaults to the caller's own.
  - Projects / settings: `project_remove` (as Remove from list; not the caller's own, nothing running). `project_update`
    gains `remove_folders` (extra folders only), `worktrees` and `instructions_file`. `settings_set` gains
    `close_to_tray` and `worktrees`. `settings_get` adds `version`, `usage` (per account: today / 30 days
    requests, tokens; plan windows; API rate limits) and `tools` (versions only as last checked this run).
  - `ask_user` for harnesses (`ade_mcp_ask.cpp`, `sess_ask_begin` / `sess_ask_poll` in `agent/loop_ask.cpp`):
    puts the caller's chat in `SS_QUESTION` while its turn streams or runs tools (behind a permission prompt
    until that closes), so the UI, `chat_list` and `chat_send` treat it like a native question. It waits up to
    `timeout_s` (default 50, for Codex's ~60 s MCP timeout). Unanswered, the question stays up and the same
    question text in the same turn resumes it; a different text replaces it. Stop or the turn's end withdraws it.
  - Still the user's only: approving permission requests, accounts / sign-in, permission rules, MCP servers, the
    agent shell, the preamble, the terminal panel's shells, harness install / login, quitting.
  State is touched only on the UI thread (calls marshaled through the browser's UI queue, 5 s each; waits poll it every 0.3 s and stop on the caller's cancel or app shutdown).
- **Caller identity**: every open session has a random token (`sess_token`). The native loop sets it per thread
  around MCP calls (`mcp_call_ctx_set`, with its cancel flag); harnesses get `ade.exe --mcp-bridge <pipe>
  --mcp-caller <token>`, and the bridge sends `{"method":"ade/caller","params":{"token"}}` first, which the server
  core keeps per connection (first one wins). Unknown callers count as ask mode with no folders.
- **Authority** (`agent/delegate.h`, pure): what an agent starts / sends to / reconfigures gets at most its own
  mode, and auto-edit / full only inside its own folders (a chat's scratch folder counts) unless it is in full mode.
  Global default mode: as for a target without folders; global instructions, turning a `read_*_md` on and adding
  project folders: full mode only; a project's defaults: the caller must reach the project at its default mode, its
  saved instructions also need the caller's folders to cover the project's (or full mode); `project_create` only
  for a folder inside the caller's (or full mode), never a UNC / device path (NTLM). A chat's scratch folder counts
  as the caller's only for chats it started. Reading (decision 43): `chat_read` / `chat_wait` messages, the pending
  question / permission / error text in `chat_list`, `chat_stop` and `chat_update` only for the caller's own chat,
  chats it started, chats in its project or in folders it covers, or in full mode (`ade_chat_readable`). Agent-started
  chats are tracked for this run (depth ≤ 3, ≤ 8 running at once; listed as "(yours)"). Default rules allow the
  read-only ones (`chat_{list,read,wait}`, `project_list`, `settings_get`); the rest follow the mode.
- **Hints of our servers** (decision 35): the hub keeps the `McpToolDef.hints` of in-process servers (configured
  servers' annotations are the server's own claim and stay ignored). The loop maps `MCP_TOOL_READONLY` to the
  read-only defaults (runs in plan / ask mode) and our `MCP_TOOL_EDITS` (data the user keeps outside the project) to
  the file-edit defaults (asks in ask mode, runs in auto-edit, denied in plan); any other MCP tool counts as running a
  program. So `browser_snapshot` / `chat_list` & co. now also run in plan mode.
- **Peregrine** (`mcp/peregrine.*`, `mcp/gateway.*`, `app/peregrine_mcp.cpp`; decision 35): the bundled
  `peregrine-cli mcp` (§11) served as the in-process server **`peregrine`** through a gateway, because its 129 tools
  are ~100 KB of schemas (~25k tokens on every request of every chat). Four tools: `help` (command index by class,
  or the schemas of named commands; read-only), `query` (read-only commands, `open_binary` / `open_program`, the
  emulator sandbox, text exports without an output file; read-only), `edit` (the annotation database: rename,
  comments, types, patches, undo, save; `MCP_TOOL_EDITS`), `export` (`export_patched`, `extract_members`, `emu_dump`,
  projects, signatures, corpus, oplog, anything given `output` / `out` / save's `path`; asks unless full). Each takes
  `{tool, args}`; a command sent to a lower class is refused with the right tool's name (classes from Peregrine's
  `readOnlyHint` plus `peregrine_classify`'s lists). One `peregrine-cli` per caller token, started on first use (the
  open program, emulator sessions and undo history persist; task subagents share their parent's), ≤ 4 at once (the
  least recently used idle one is closed), closed after 15 idle minutes (checked every 30 s) and at exit with a
  stdin close so Peregrine saves its database; a child that died is restarted on the next call, which says its
  state is gone. Calls: 10 min timeout, the caller's stop cancels. Children get `PEREGRINE_NO_CRASH_DIALOG=1`;
  databases stay in Peregrine's own folder (shared with its GUI) except in scratch runs (`--data-dir`:
  `<data>\peregrine` via `PEREGRINE_DATA_DIR`). Harnesses reach it like `ade` (`--mcp-bridge`, caller token); their
  appended instructions include a `Reverse engineering` hint (active vs opt-in via `settings_set {"peregrine": true}` /
  `peregrine-cli`) plus the bundled `peregrine` skill, and toggling `g_config.peregrine` syncs the pipe immediately and
  reloads idle `loadSession`-capable harness chats on the next turn. The native preamble points at the bundled
  `peregrine` skill. Not registered when no `peregrine-cli` is found (`ADE_PEREGRINE=<exe>` overrides the bundled one).

## 10. Skills

As built (`project/skills.*`, `agent/tools_skill.cpp`): a later scope replaces a same-named skill: bundled →
`~\.agents\skills` → `~\.claude\skills` → `<config>\skills` → per root (extra roots first, main last) `.agents` →
`.claude` → `.ade`. Limits: 200 skills, 8 KB frontmatter. The `skill` tool takes `{name, file?}` (files inside the
skill folder, since `read` refuses paths outside the roots). Scratch runs (`--data-dir`) skip the home folders.
`web_fetch` (`agent/tools_web_fetch.cpp`): https, plus http for localhost; 5 MB / 30 s; HTML → markdown via
`text/html2md` (only `<main>` / a single `<article>` when present; nav / footer / hidden dropped, aside kept).
Bundled skills: `ade-browser-testing`, `windows-from-bash`, `git-workflow`, `skill-authoring`, `peregrine`
(reverse engineering through the `peregrine` server's tools, §9).

Agent Skills (`SKILL.md` + frontmatter `name` / `description`) are read by Claude Code, Codex and Antigravity, so one
format serves every backend. Discovery: bundled (`<exe>\skills`), user (`%APPDATA%\multi-acc-ade\skills`, optionally
`~\.claude\skills`, `~\.agents\skills`), project (`.ade/skills`, `.claude/skills`, `.agents/skills`). Native loop:
index in the prompt + `skill` tool returning the body. Harnesses (`skills_scan_ade`, decision 64): appended `## Skills`
index listing Overseer's own skill folders (`<exe>\skills`, `<config>\skills`, `<root>\.ade\skills`, with `SKILL.md`
paths and harness-specific filtering so `.claude` / `.agents` / `.gemini` skills aren't duplicated), plus read-only
ACP `ro_roots` for those skill folders and `<exe>\bin` prepended to `PATH`.

## 11. Bundled programs and runtimes

| Program | Why | How |
|---|---|---|
| ripgrep, fd, jq | fast search / find / JSON; models use them fluently | bundled in `<exe>\bin` (prepended to the agent's PATH) |
| Git for Windows | git + **Git Bash = the agent shell** (Claude Code needs it too) | detected (sane-win-term's logic); offered if missing, never bundled |
| Embeddable CPython (~12 MB zip, PSF) | throwaway scripts; models write Python most reliably and the stdlib covers scratch work (json, re, pathlib, csv, sqlite3, urllib, subprocess, zipfile) | bundled in `<exe>\bin\python` (stdlib only; `._pth` isolates it, `sitecustomize.py` restores the script folder on `sys.path`); extra copies `python3.exe` and extensionless `python` (see below) |
| Peregrine CLI (`peregrine-cli.exe`, ~12 MB, MIT; ours) | reverse engineering: loaders, disassembler, decompiler, emulator, patching; the `peregrine` MCP server's backend (§9) | bundled in `<exe>\bin` (the CLI is on the agent's PATH too) |
| uv | only for Python-packaged MCP servers (`uvx …`) and scripts that really need pip packages | download on demand |
| Node | only for npm-packaged MCP servers (`npx …`) and npm-only harness adapters | download on demand |

As built (`tools/bundle_tools.ps1`): pinned + SHA-256-checked ripgrep 16.0.0, fd 10.5.2, jq 1.8.2, CPython 3.14.10
embeddable, Peregrine 0.3.0 (the release's `peregrine-cli.exe` + its license files at the tag; `ADE_PEREGRINE_EXE=`
ships a local build instead), cached in `third_party/bin-cache/`, copied to `<exe>\bin` during the build
(`ADE_BUNDLE_TOOLS=0` skips).
The agent shell prepends `bin;bin\python` and sets `PYTHONUTF8=1`, `PYTHONDONTWRITEBYTECODE=1`. Measured
2026-12-04 on this machine: launching any file named `python.exe` costs 0.1–1 s in process creation (even jq
renamed to it); `python3.exe` / `python` copies start in ~50 ms (Python's own start-up ≈ 35 ms), so Git Bash
resolves to those. `package` target → `dist/multi-acc-ade-<version>-win-x64.zip`; notices in
`THIRD_PARTY_NOTICES.md`. Help → Setup (Git for Windows check, `winget` on click) and Help → Tools (versions).

Rejected for scripts: Bun (100–160 MB), Lua (stdlib lacks JSON / regex / dir walk / HTTP → more failed scripts),
QuickJS (not Node-API compatible; models write `require('fs')`). One-liners stay in bash / sed / awk / perl.
| Harnesses | `claude-agent-acp` (+ its `claude`), `codex` / `codex-acp`, `agy` | detected; vendor download offered on first use, run unmodified |

Downloads: pinned versions + SHA-256 in a table, into `%LOCALAPPDATA%\multi-acc-ade\tools`, always with a prompt.

## 12. GUI (`src/app`)

Look as built (decision 19): compact Material 3 style, Antigravity-like. `app/theme.*` holds the tonal palette
(page < surface < container < container_high, primary / primary container, Light + Dark + Follow Windows) and the
ImGui style (filled fields without outlines, tonal buttons, flat tabs, small radii (3–6), thin scrollbars, no collapse
arrows). Icons are Segoe Fluent Icons (Windows 11) / Segoe MDL2 Assets (Windows 10) plus custom vector glyphs missing from the
system fonts (`ICON_UNARCHIVE`, U+F8F0 in `app/font_icons.*`), merged into the UI fonts for
U+E700–F8FF so labels can say `ICON_ADD " New session"` (`app/icons.h`); they are drawn at 90 % and lowered by
0.165 em (a GlyphOffset that scales with the size: the main fonts' reference size is 100 px) so inline icons center on
the cap height, and `ui_icon` centers standalone icons on their glyph bounding box. Shared controls in
`app/ui_widgets_material.cpp`: `ui_button` (tonal / filled / text / danger), `ui_icon_button`, `ui_nav_row`,
`ui_section_header`, `ui_begin_chip_combo` (composer selectors), `ui_combo_begin` (combo with a chevron),
`ui_checkbox`, `ui_begin_pane`, `ui_begin_dialog` (dialog windows).

Interaction look (decision 24), all central, through two ImGui context hooks (no edits to ImGui):
- **Overlay scrollbars** (`app/ui_widgets_scroll.cpp`): style `ScrollbarSize` is 0, so ImGui reserves no gutter and
  draws no bar. Every window that overflows (not `NoScrollbar`, not tooltips) gets a thin bar on top of its content,
  shown while the mouse is over the window or a child of it, while it is wheeled or the bar dragged, and faded out
  ~1 s later (`app_wake_in` keeps frames coming only while it fades). A child without padding of its own (lists whose
  rows reach the edges: chat, sessions, files) gets its vertical bar in the parent's padding beside it, off the rows'
  trailing buttons. `NewFramePost` does the input (hovering the bar claims `HoveredId`, a click claims `ActiveId`,
  drag / click-to-seek via `SetScrollY`), `EndFramePre` draws. Custom scroll areas (terminal) use `ui_scroll_fade`.
- **No hover boxes** (`app/ui_widgets_hover.cpp`): `HeaderHovered` / `HeaderActive` / `TabHovered` are an invisible
  marker color (`theme_hot`); custom rows mark themselves with `ui_hot_rect`. After the frame, text and icons inside a
  marker in the hovered (or nav) window light up: on_surface_variant → on_surface, on_surface → primary. Selection
  fills (selected session, selected combo item, selected tab) stay. Text buttons (`UI_BTN_TEXT`) underline instead.
- **Tooltips**: `ui_tooltip` / `ui_item_tooltip` / `ui_begin_tooltip` (and `theme_help`) give tooltips their own
  padding and wrap at ~30 em. A tooltip otherwise takes `WindowPadding` from the style stack at its Begin, so a
  `WindowPadding` pushed for a child is popped right after `BeginChild`, not after `EndChild`.

Fonts: UI Inter (embedded; Segoe UI if missing), emphasis Inter Medium, code / terminal Cascadia Mono → Consolas,
all stb_truetype at the exact pixel size. Everything they lack goes to one DirectWrite source merged last into each
(`app/font_dwrite.cpp`, an `ImFontLoader`; choice rules in `text/font_fallback.h`, tested): per code point it picks
an installed family by class — emoji: Noto Color Emoji → Segoe UI Emoji (laid out with U+FE0F so text-default emoji
❤ ☀ ⚠ 🛠 get their color glyph); text-style symbols (✓ ✔ ⚙ ▶ ♥): Noto Sans Symbols 2 / Symbols → Segoe UI Symbol;
kana → Noto Sans JP / CJK JP → Yu Gothic UI → Meiryo; Hangul → Noto Sans KR → Malgun Gothic; Bopomofo → Noto Sans
TC → Microsoft JhengHei UI; Han by the reader's languages (Windows preferred UI languages, then the locale: ja / ko /
zh-Hant / zh, default Simplified) with the other CJK families after it — else DirectWrite's system fallback (any
other script). The character is laid out with `IDWriteTextLayout` at the main font's em size (its hhea height →
em), drawn with Direct2D into a WIC bitmap twice (white and black brush, color fonts on): identical = a color glyph
(RGBA, `Colored`, untinted), brush-colored = an alpha glyph tinted like text. Lazy: DirectWrite starts on the first
missing glyph, each glyph is rasterized once per size and cached by ImGui's dynamic atlas. The main fonts exclude
the emoji code points (and the symbol blocks around them, `fallback_main_exclude_ranges`) so Inter's monochrome ❤ ☀
⚠ don't win. Default-ignorables (VS15/16, ZWJ, tags) are zero-width. Limits: ImGui draws one glyph per code point, so
ZWJ sequences (👨‍👩‍👧), skin tones (👍🏽 = 👍 + swatch) and flags (🇯🇵 = J P letters) show as their components, and
complex scripts (Arabic joining, RTL, Indic / Thai marks: dotted circles) aren't shaped. The terminal centers each
glyph on its cells (wide = 2), scaling wider glyphs down.

Shell as built (`app/shell.*`, no ImGui docking): the window has no system caption (`WM_NCCALCSIZE` keeps only the
side / bottom resize frame, so DWM shadow, Windows 11 corners and Snap stay); our compact title bar (2.1 × the font size) draws the logo
(no tile, centered by its bounding box, the same space left of it as above / below it and up to the `File` text), the
menus (a menu-bar window, so `HOOK_MENU` hooks still merge into `File` / `View` / `Help`; the labels have no hover
box, they light up to full ink when hovered or open), the active session's `project / title`, a zoom badge (for 2.5 s
after a zoom change, then fading; never at 100 %), the side panel toggle and the caption buttons. `WM_NCHITTEST`
(`shell_hit_test`) returns `HTCAPTION` for empty title bar space, `HTTOP*` for the top resize edge and
`HTMAXBUTTON` on maximize (Snap layouts flyout). Areas: sidebar on the page color, always shown (decision 22)
(DOCK_LEFT panels + Accounts / Settings rows), the center card (DOCK_CENTER) and the side card with Material tabs
(DOCK_RIGHT: Browser, Changes, Files, Terminal, also listed in the View menu; hidden / shown by the title-bar button
left of the caption buttons, View > Side panel or Ctrl+Alt+B, decision 79; revealing a tab shows it again; Ctrl+J / Ctrl+` shows the Terminal tab, or
goes back to the tab shown before it; `panel_focus` selects a tab); a bottom card exists for DOCK_BOTTOM panels
(none now); DOCK_FLOATING panels are normal ImGui windows toggled from the View menu (Scratchpad, decision 75);
splitters between them (double click resets). Sizes / selected tabs are saved in `layout.ini`
(`[AdeShell][Layout]`), the Projects sidebar's folds (each group, Pinned, Archived, Chats' "Show more") beside
them (`[AdeProjects][Folds]`; without the section, first run: Chats and the last used project open). Panels
are ImGui windows named by their title, undecorated, kept behind dialogs and popups. Dialogs, popups and menus
have no drop shadow (outline only; user's choice).

Interface zoom (`[General] UiZoom`, default 120 %, 50–300 %): Ctrl+= / Ctrl+- step through `theme_zoom_steps`,
Ctrl+0 resets, also View menu and Settings > General. `theme_scale()` = monitor DPI × zoom and sizes everything
(ImGui style sizes, fonts, shell metrics, terminal); the web page in the browser panel keeps the DPI scale only.
The font size setting multiplies on top (default 17 px against the style's 15 px base, so text is larger than the
padding around it).

Panels:
- **Left**: New chat, search, Pinned (sessions of any group, newest first), the Chats group, projects (→ sessions;
  running / waiting / done badges), Archived (folded). An open chat with subagents gets a chevron in its row's left
  margin and its subagents as indented rows below (vertical guide line, dot or check, title, elapsed time while
  running; click = open it as above), unfolded while one runs unless the user picked otherwise for that chat
  (`app/projects_panel_subs.cpp`). Agent-started chats also stay in their own group. Hovering a session shows Pin / Archive buttons (also in its
  context menu); the flags are `pinned` / `archived` in the session file's header line (`session_set_flags`,
  `sess_set_flags` for open sessions); changing them keeps the file time (the lists' activity order). Archiving
  from the panel closes the chat's tab and shows a toast with Undo (also Ctrl+Z outside text fields), which puts the
  old flags back and reopens the tab (decisions 36, 42). A session row drags onto another group (its header or one
  of its rows; Pinned / Archived rows drag but don't take drops) to move it there, as does its menu's *Move to*;
  a toast offers Undo (decision 53). Hover buttons
  over a row are shown by a rect test that stays true while one of them is held (`row_hovered`), not by
  `IsWindowHovered()` / `IsItemHovered()`: those turn false on the press, the buttons vanish and the click is lost.
- **Center**: tab strip of the open sessions (`app/chat_tabs.cpp`). Closing a tab (x, middle click, the panel's
  Close, `chat_update` open=false) goes through `state_close_tab`: an idle session is closed, a busy one (turn
  running or messages queued, incl. waiting on a permission / question) loses only its tab (`OpenSession::background`)
  and keeps running; its row in the left panel keeps the badge and opens the tab again, and it is closed once idle
  (decision 42).
  Transcript — markdown (headings, lists, tables, code with syntax highlight, links), user message boxes with sent time,
  Copy, and an **Unsend** button on the previous prompt (moves text and attachments back into the composer and drops
  the message from the session / harness memory, stopping a running turn first and confirming when files were edited),
  thinking collapsed, tool calls as compact rows (expand → args / output / diff; two or more in a row fold into one group row),
  inline permission prompts (allow / deny with an
  optional message), running todo list pinned on top, per-turn tokens / cost.
  Subagents (decision 55; `app/subagents.*`, `app/chat_subagents.cpp`): a chat's subagents are its `task` calls'
  inner agents and the chats its agent started with `chat_new` (`ade_spawned_children`). Above the status line,
  while one runs, a "N subagents working" bar ("· 2 finished"); a click unfolds the list (≤ 6 rows, then scrolls):
  dot, title, "running · 35 s" / "done · 1 min" / "failed"; a row opens it. A task subagent opens in the
  **subagent view**: the Chat panel shows its transcript (live while it runs) in place of the chat's, with a bar
  above (back arrow / Esc, "Subagent <description>", status) and nothing below the transcript (no composer, status
  line or subagents bar); no rewind menu there. Permission prompts of the subagent still show (they are the chat's).
  Clicking the chat's row / tab or another chat closes the view, as does Esc outside text fields, popups and dialogs.
  A chat subagent opens its tab.
  Under the todos, a **Background tasks** strip
  (`app/chat_bgjobs.cpp`; folds like the todos, ≤ 5 rows then scrolls): running first, each row a status dot, the
  description (else the command), "running · 1 min 5 s" / "exit 0 · 6 s" / "stopped" and a Stop button; clicking a
  row opens the task's window (status, Stop, description, the full command word-wrapped and selectable, folder,
  output so far in mono, live, following the end unless scrolled up, Copy). A note the app sent the agent
  (`PF_APP_NOTE`) is drawn as one foldable row ("Background shell 1 exited with code 0 after 6 s", "Instructions
  changed: the agent got the new version"), not a bubble.
  Text selection (`app/text_select.cpp`, pure order / joining in `text/text_sel.*`): drag over the transcript
  selects in reading order (double click: a word; dragging past the list's edge scrolls), Ctrl+C / Ctrl+Insert or
  the right-click menu copies, Esc clears. Every piece the flow layout draws passes `textsel_piece` (highlight,
  word pick, I-beam, copy); the points are kept in the list's content space so they scroll with the text. Links
  open on a release without a drag.
  Find in chat (decision 70; `text/chat_search.*`, `app/chat_find.*`; Ctrl+F, View → Find in chat…): a Material
  search bar above the transcript (prefilled from any single-line chat selection) with live match counter, Match
  case (`Aa`), Match whole word (`ab`), Previous / Next (`Shift+Enter` / `Enter`, `Shift+F3` / `F3`) and `Esc` to
  close; highlights all visible matches across markdown prose, inline spans, tables, code blocks, notices, attachment
  chips, tool headers and expanded thinking / tool bodies, and scrolls the active match into view.
  Search all chats (decisions 71, 78; `project/session_search.*`, `project/session_index.*`, `app/chat_search_ui.*`;
  Ctrl+Shift+F, View → Search all chats…): searches across all saved `.jsonl` sessions and open in-memory /
  live-streaming chats (`Chats` and every project) on a background worker thread over an in-memory index of every
  chat's searchable strings, using the same `text/chat_search.*` matching rules, with `Aa`, `ab`, and a
  persisted **Include archived** checkbox (`[General] SearchArchived`, default on); displays grouped chat results
  with `Archived` badges and highlighted context snippets, and opening a result activates that session and jumps the
  in-chat Find bar directly to that match (auto-expanding any folded tool-call run containing it).
- **Composer**: multi-line input, `@file` fuzzy mentions, image paste / drop, slash commands (`/compact /rewind
  /model /account /mode /clear /init /watch /fix /review`), `[account][model][effort][mode]`, Send / Stop, queue while running (the
  queued prompts are listed above the status line, each with Send now / Remove).
  Suggested replies (decision 45; `text/suggest.*`, `app/chat_suggest.cpp`): when the agent's last message ends
  with a `<suggested-replies>` block (one reply per line), the block is hidden from the message (also while it
  streams, and from Copy and a subagent's result) and, once the turn has ended normally, its lines (≤ 5) are pill
  buttons right-aligned above the status line: a click sends the line as the next user message, a right click puts
  it into the composer to edit. Gone once the transcript moves on. Dev: `ADE_DEMO_SUGGEST`.
  Pull requests (`app/chat_prs.cpp`, §6 "Pull request CI"): a card above the suggested replies, one row per watched
  pull request: state dot, "PR #12 owner/repo" (click opens it in the browser), "checks running · 3 of 5 done" /
  "all 5 checks passed" / "2 of 5 checks failed" / merged / ..., an "Auto-fix on / off" switch and x (stop
  watching). Until the user picks, a second row asks "If CI fails, fix it without asking?" [Fix automatically]
  [Ask me first]; a result arriving first counts as Ask. A CI note in the transcript is one foldable row ("Pull
  request #12 (owner/repo): all 5 checks passed"). Dev: `ADE_DEMO_PR`.
  Attachments as built (decision 28; `agent/attach.*`, `app/chat_attach.cpp`): chips above the input (icon, name,
  size / lines, x; hover = text preview / path; right click = Insert as text / Remove), filled by the paperclip
  button (multi-select picker, `PICK_FILES`), files dropped anywhere on the window (`WM_DROPFILES` via an
  `APP_MSG_HOOK`) and paste into the composer (a wrapped ImGui clipboard getter: Explorer-copied files, a bitmap /
  `PNG` clipboard image, or text of >= 40 lines / 4000 bytes become attachments; shorter text pastes as usual).
  Kinds: images / PDFs (sniffed) as base64 media; text files (BOM / UTF-16 decoded, CRLF -> LF, <= 1 MB) as a
  `PART_TEXT` with `name` set ("Attached file: <name>" + content; drawn as a chip, left out of titles and rewind
  text); binary files, folders and too-large text / PDFs as a note with their path. Images over 3.75 MB are
  re-encoded by WIC (PNG, then smaller PNG / JPEG down to 1024 px). At most 16 per message; a prompt of
  attachments only is titled by the first one's name.
  Image previews (decision 41; `app/image_preview.h`, `image_cache.cpp`, `image_view.cpp`): an image chip leads
  with a thumbnail, hover shows a larger preview with its size and path; sent images (attached or from tools) are
  thumbnails in the message (up to 12 lines tall, several in a row wrap); a click on either opens a full-window
  viewer (click / Esc closes). Documents and images that don't decode stay chips.
  Drafts per session (`app/chat_drafts.cpp`): the composer's text and attachments belong to the shown session; on a
  switch they are parked under the old session (`<project>/<id>`) and the new one's come back. In memory only. A
  blank session with a draft isn't dropped when left (decision 26); deleting a session drops its draft.
- **Right** (tabs): Browser, Changes (session's edited files, diffs, revert per file), Files (`app/files_panel.cpp`: lazy tree + search for the active project / chat scratch folder),
  Terminal (sane-win-term's library: user shells, harness logins).
- **Title bar tasks indicator** (`app/tasks_header.h`, `app/tasks_panel.cpp`, decision 60): frameless indicator to the
  left of the window caption controls (`N running tasks` with pulsing dot + chevron when active, `N finished tasks` +
  chevron when only finished items remain, or static `No running tasks` with no chevron / popup when empty). Click opens
  a dropdown grouping items by type (**Commands**, **Subagents**, **Agent chats**, running first / active chat first,
  with the owning chat shown when multiple chats contribute); clicking a command opens its floating live detail dialog
  (shared with the per-chat strip), clicking a subagent or agent chat opens it.
- Windows: Accounts manager, Settings, MCP servers, Skills.
- **Command palette** (decision 77; `app/palette.*`, `app/palette_items.cpp`, `text/palette_match.*`; Ctrl+Shift+P,
  also from the terminal; View → Command palette…): a search box centered in the window (its top fixed where a full list would be centered, so it doesn't jump while typing) over one list of everything —
  menu commands, side panels / floating windows / themes, every Settings row, saved chats of all projects (newest
  first), projects (New session in / Project settings / Open folder) and accounts. Menu commands are self-registering
  `COMMAND(fn, menu, label, shortcut, keywords)` rows; the File / View / Help menus draw them with `MENU_COMMAND`, so
  menu and palette can't drift. Everything else comes from `PALETTE_SOURCE` functions run when the palette opens;
  each Settings page lists its rows in a `PaletteSetting` table next to its draw code. Matching (pure, tested): every
  query word must match the label (start > word start > inside a word, the last only for 3+ letters), else the start
  of a detail / keyword word, else starts of label words in order, fewer pieces first ("sac" → Search all chats, "zoin"
  → Zoom in; letters inside words don't count, so "clean" doesn't find "Watch CI of pull requests…"), else — words
  of 4+ letters — a word start with a typo: a neighboring QWERTY key incl. the number row (o ↔ i p k l 9 0), two
  swapped letters, a left-out letter ("setings", "lyout"; not the word's first) or a doubled one ("zooom"); one
  typo, two from 8 letters, found by a small bounded search (step budget per item); typo matches rank below exact
  ones. Matched letters are drawn bold
  in the accent color. An empty
  query lists recent picks first (last 8, saved in `layout.ini` as `[AdePalette][Recent]`, keyed by kind + the
  item's ids so a renamed chat stays), then commands, view items, settings, chats, projects, accounts.
  ↑ / ↓ (wrap) / PgUp / PgDn / Enter / Esc; a moved mouse selects, a click runs; clicking elsewhere closes it.
  Picking a setting opens its page, scrolls the row into view and flashes it (`ui_jump_arm` / `ui_jump_scope`:
  `ui_row_label`, `ui_checkbox` and `ui_separator_text` check the armed label while a Settings page draws).
- Unfocused notifications (taskbar flash + toast) when a session finishes or waits for permission.
- **Closing / quitting** (`app/quit.*`, decision 47): `WM_CLOSE` (the X, Alt+F4, the taskbar's Close) quits, or with
  `[General] CloseToTray` (Settings → General → Window, default off) hides the window behind a notification-area
  icon while sessions keep running (click: show; right-click: Open / Quit). Every quit path (the X without the
  setting, File → Exit, the tray's Quit) asks first while any open session is `sess_busy` ("N agents are still
  running", live count; Quit / Cancel), showing and focusing the window for it; with nothing running it quits at
  once. A hidden window draws no frames (like minimized). A second launch posts `instance_show_message` to a
  hidden owner, which shows itself. Exit is fast (decision 72): the window hides at once, `HOOK_SHUTDOWN` only
  persists and lets children end gracefully (side by side through `app_exit_work`, 3 s at most), then the process
  terminates without freeing anything.

## 13. Storage and dev flags

- `multi-acc-ade.ini` next to the exe (portable; only when `filetrust_portable_check` trusts it: no Mark of the
  Web, other users can't change it or its folder, else ignored with the reason in Settings > About) else
  `%APPDATA%\multi-acc-ade\`: UI, defaults (`[Defaults]`
  `<slot>=<model>:<effort>` per provider / harness, §5), account metadata (no secrets), global instructions
  (`instructions.md` beside it), MCP servers, permission rules, the View > Scratchpad text (`scratchpad.txt`).
- Projects: one `projects.ini` in the config folder (id = FNV-1a 64 of the normalized root path); a project may
  opt into a committed `.ade/` folder (instructions, rules, MCP, skills) that overrides it.
- `accounts.ini` (config folder, no secrets), `usage.ini` (data folder, per account per day). Secrets over one
  Credential Manager blob (2560 B) are split into `…/acct/<id>/2..8`. `--data-dir` switches the credential
  prefix to `multi-acc-ade-scratch/<hash>/` so scratch runs never see real secrets. Paths: `project/paths.h`.
- Sessions: `%LOCALAPPDATA%\multi-acc-ade\sessions\<project>\<session>.jsonl` + checkpoints.
- Browser profiles: `<data>\browser` (`browser-dev` for a dev build, §15.31). One Overseer per data folder, plus
  one dev build: a second launch brings the running window to the front and exits.
- Atomic writes (temp + `MoveFileExW(REPLACE_EXISTING)`).
- Dev flags: `--ini none|<file>`, `--data-dir <dir>` (scratch sessions + credential target prefix), `--shot <png>
  --after <ms>`, `--exit-after <ms>`, `--prompt "<text>"`, `--fake-provider <recording>` (replays recorded SSE so GUI
  runs cost no tokens). Scripted runs (`--shot` / `--exit-after`) never block on a dialog: asserts (ImGui's too) and
  CRT errors go to stderr, abort / crashes show no message box.
- Dev environment variables (read by the panels themselves): `ADE_THEME=light|dark|system`,
  `ADE_CHAT_SCROLL=top|<px>`, `ADE_DEMO_MESSAGES=<n>` (demo transcript size), `ADE_CHAT_PERF=<file>` (frame timings),
  `ADE_OPEN=accounts[:<id>|:add<n>]|settings[:<page>]|project[:<id>]`, demo states `ADE_DEMO_CHAT`,
  `ADE_DEMO_PERMISSION`, `ADE_DEMO_QUESTION`, `ADE_DEMO_TODOS`, `ADE_DEMO_QUEUE`, `ADE_DEMO_SUGGEST`, `ADE_DEMO_PR`, `ADE_DEMO_STATUS=tools|retry|error`,
  `ADE_DEMO_CHANGES=1|split`, and for replay runs `ADE_DEMO_SEND=<text>` (sent once the session has an account),
  `ADE_DEMO_OPEN=1`,
  `ADE_DEMO_ANSWER=allow` (with `--data-dir` only, as `ADE_DEMO_CLICK`: they answer permission prompts),
  `ADE_DEMO_REWIND=<msg>[!]`, `ADE_DEMO_ATTACH=<path>;<path>…` (composer attachments at
  start), `ADE_DEMO_DRAFT=<text>` (composer text at start), `ADE_DEMO_TEXT=<UTF-8 .md file>` (the demo transcript is just
  that file as one reply, no live stream: font / script checks). The demo transcript shows only with an `ADE_DEMO_*` variable;
  otherwise the Chat panel offers "Add a project folder" / "New session". Also `ADE_OPEN=setup|tools`,
  `ADE_DEMO_NO_GIT=1`, `ADE_DEMO_CHATGPT=1|waiting|signed-in|welcome`, terminal: `ADE_TERM_CMD=<cmdline>|shell`,
  `ADE_TERM_DIR`, `ADE_TERM_ENV=<NAME=VALUE>`, `ADE_TERM_TYPE` (escapes `\r \n \t \e`, `\p` = 0.8 s pause),
  `ADE_TERM_KEYS` (posted as key messages), `ADE_TERM_SELECT=all|r0,c0,r1,c1`, `ADE_TERM_HEIGHT=<0.2..0.9>`.
  Mouse: `ADE_DEMO_CLICK=<step>;…` (`app/click_dev.cpp`; steps `x,y` left click, `k<x>,<y>` Ctrl+left click, `rx,y` right click, `mx,y` hover,
  `sx,y,n` wheel n notches there, `dx,y,x1,y1[,ms]` drag (held ms at the end), `cx,y` double click, `w<ms>` wait;
  client pixels as in `--shot`, from 1.5 s after start) feeds ImGui
  directly and makes the window ignore real mouse messages, so the real cursor is never moved or able to interfere.
  `ADE_CHAT_COPY=<file>`: chat selections are written there when a drag / double click ends (not the clipboard).
  `ADE_CHAT_FIND=<query>[;case][;word][;step=N]`: opens the Chat Find bar at startup and steps `N` matches.
  `ADE_CHAT_SEARCH_ALL=<query>[;case][;word][;no-archived][;jump=N]`: opens Search all chats at startup (and optionally jumps to row `N`).
  `ADE_PALETTE=<query>[;run]`: opens the command palette at startup with that query (and runs the top row).
- Chats as built (`project/chats.h`): reserved pseudo-project `chats` (never in projects.ini / ProjectTable),
  sessions in `sessions\chats\`, each chat a private scratch folder `<data dir>\chats\<session id>\` created on the
  first send and used as the tool / shell / harness / checkpoint root (also the Terminal start folder and the
  Changes panel base); no instruction files — the project-instructions slot says the conversation isn't tied to a
  project; global defaults; shared browser profile `p-chats`. Projects panel: pinned "Chats" group ("+ New chat",
  newest 8 + "Show N more"); delete offers to delete the scratch folder (guarded: only `<data dir>\chats\<id>`,
  links unlinked, never followed). File > New chat (Ctrl+N). Empty Chat panel: New chat, Add a project folder…,
  New session in <recent>. Blank sessions (untitled, unpinned, no messages, idle; a chat also without a scratch
  folder) are deleted when left: another tab becomes active, the tab is closed, or at exit (§15.26).
  `state_turn_context` takes the session id. Dev: `ADE_DEMO_NEW_CHAT=1|readme`, `ADE_DEMO_PLAN=1` (made-up plan usage).
- Terminal panel as built (`app/terminal_panel.cpp`, `app/terminal_dev.cpp`; decision 49): sane-win-term's
  tabbed terminal as a library (`third_party/sane-win-term`, `include/sane_term.h`) drawn into the "Terminal" side
  panel tab: its tab strip, `+` menu (every shell, Admin, Open in), settings window (gear), hotkeys, links, admin
  tabs through `sane-term-broker.exe` next to Overseer.exe. The main loop hands it every message
  (`sane::dispatch_message`: keys go to the terminal while it has them), wraps the window procedure
  (`sane::wnd_proc`: real vs. posted / injected input), and calls `new_frame` / `end_frame` / `after_frame` /
  `tick`. Our shortcuts Ctrl+, Ctrl+J and Ctrl+` win over its hotkeys (`Host.host_key`). New tabs start in the
  active session's root unless its settings name a default directory (`Host.work_dir`). Its settings live in
  `sane-term.ini` in our config folder (none with `--ini none`). The first time the panel is shown it opens the
  terminal's start-up tabs (default: one default shell). `terminal_open(TermOpen)` (harness "Sign in…") opens a
  command tab (`sane::open_command`).
  Shell code blocks in the transcript (fence `bash` / `sh` / `shell` / `zsh`, `powershell` / `ps1`, `pwsh`, `cmd` /
  `bat`) get a Run button next to Copy (`terminal_run_code`, `app/terminal_run.cpp`; decision 51): a new tab of
  that shell (Git Bash, Windows PowerShell, PowerShell 7 when installed, cmd) in the active session's root, the
  block typed into it once the shell has printed something (+0.5 s; typed anyway after 15 s).
- End-to-end GUI check without tokens: seed a scratch data dir (projects.ini, accounts.ini, a project folder), then
  `Overseer.exe --ini none --data-dir <scratch> --fake-provider K:\source\multi-acc-ade\tests\data\loop\replay --shot
  <abs>\x.png --after 5000 --exit-after 6000` with `ADE_DEMO_SEND=<text>` (absolute paths: the bootstrap changes the
  current directory to the exe folder).
- Chat panel (`app/chat_view.h`, as built): markdown via `text/markdown` + `app/md_flow` (run-based layout, the
  same code measures and draws), per-width height cache and visible-only drawing (2000 messages ≈ 0.1 ms / frame),
  composer selectors from `ChatComposerModel`. Replacing / truncating a transcript in place needs another
  `chat_set_transcript` call (appends are picked up). `text/diff` (`diff_lines`, `diff_words`) serves the Changes
  panel.

## 14. Dependencies

| Library | Why | Notes |
|---|---|---|
| Dear ImGui | GUI | as in peregrine (docking branch; the app's own shell, no dock spaces) |
| Inter | UI font | embedded; code font Cascadia Mono → Consolas, emoji / CJK / other scripts from the installed fonts via DirectWrite (Noto when installed) |
| CEF (BSD) | browser panel + agent browser | binary distribution fetched by `tools/cef_setup.ps1`, C API only, not in git |
| libzcomms (MIT, same author) | shared code of the sibling Win32 / ImGui apps | git submodule `third_party/libzcomms`, statically linked per area (decision 48) |
| sane-win-term (same author) | the terminal panel (VT emulator, ConPTY, shells, admin-tab broker) | git submodule `third_party/sane-win-term`, static library `sane_term` + `sane-term-broker.exe` (decision 49) |
| libcodeedit (MIT, same author) | syntax highlighter, code text buffer, smart auto-indent, autocomplete, Vim mode, `CodeCanvas` ImGui widget | git submodule `third_party/libcodeedit`, `ce_core` + `ce_ui` (decision 68) |
| Windows SDK | WinHTTP, Credential Manager, ConPTY, D3D11, DWM, Shell, DirectWrite + Direct2D + WIC (fallback fonts) | |

Written ourselves: JSON (peregrine), SSE, MCP client / server (server from peregrine), ACP client, markdown → ImGui
renderer, syntax highlighter (tokenizer tables), diff (Myers), HTML → markdown, glob matcher. The terminal (VT /
ConPTY) is sane-win-term's library (same author, git submodule `third_party/sane-win-term`, decision 49). Bundled executables (rg, fd, jq, script runtime) are not linked, only shipped.

## 15. Decision log

1. Two backend kinds (native loop for API keys + ChatGPT, ACP harnesses for Claude / Codex / Antigravity plans):
   the only ways to use all three subscriptions inside the providers' rules as of 2026-12 (§1).
2. ACP for every harness instead of three bespoke integrations: one client, the vendors maintain the adapters.
3. CEF with off-screen rendering into a shared D3D11 texture instead of WebView2: the browser is a normal ImGui panel
   (docking, popups over it), pinned engine; cost: ~250 MB and regular CEF bumps.
4. CEF C API only: keeps virtuals / C++ wrapper code out; manual ref counting is contained in `app/cef_ref.h`.
5. Git Bash is the agent's default shell: models write POSIX shell best and Claude Code needs Git Bash anyway.
6. Code shared with peregrine / sane-win-term is copied, not a shared library. (Superseded: libzcomms, decision 48;
   the terminal is sane-win-term's library, decision 49.)
7. MIT open source.
8. Provider switching inside a session is allowed; signatures / encrypted reasoning are dropped at the switch.
9. Secrets only in Windows Credential Manager.
10. Embeddable CPython (stdlib only) is the bundled script runtime; Node / uv only on demand for MCP servers.
11. All of `AGENTS.md`, `CLAUDE.md`, `GEMINI.md` are read by default.
12. Exe `ade.exe` (now `Overseer.exe`, decision 20).
13. Gemini over `streamGenerateContent`, not the Interactions API: it serves every current text model, returns
    thought signatures per part (our transcript shape) and has a stable schema; Interactions changed its stateless
    format in 2026-05 and stores server-side by default. Revisit when a needed model / feature is Interactions-only.
14. MCP client speaks both the stateless 2026-07-28 protocol and the session-based ≤ 2025-11-25 one.
15. Bundled Python is launched through `python3.exe` / extensionless `python` copies (file-name-specific launch
    delay for `python.exe` measured on this machine).
16. Sign in with ChatGPT uses OpenAI's documented open-source token sharing (dynamic client registration), the
    public Responses endpoint, and nothing from ChatGPT's private backend.
17. Browser sandbox through CEF's bootstrap (user's choice, 2026-12-04): ade.exe = bootstrap, the app is ade.dll.
    Cost: the app needs the CEF files next to it (chrome_elf.dll at least; libcef stays optional at start).
18. Installed harness CLIs get one auto-added account that uses the vendor's default login in place (no config dir,
    no environment override) — never a copy of their credentials (terms, and rotating refresh tokens).
19. UI redesign (user's request, 2026-12-04): compact Material look like Antigravity instead of stock ImGui. A fixed
    shell (custom title bar, sidebar, cards, splitters) replaces ImGui docking: panels can no longer be dragged into
    arbitrary docks, in exchange for a layout that reads as one app. Icons come from the Windows icon fonts (no new
    dependency).
20. Product name **Overseer** (user's choice, 2026-12-04): only what the user sees changes (exe / dll names, window
    title, version info, icon, texts, the name agents are told); internal names and on-disk locations stay, so existing
    settings, sessions and credentials keep working. Logo (user's pick of the abstract monochrome options in
    `assets/logo-options/`, option 7A "hub"): a center disc with three satellites on a broken orbit, light graphite /
    white gradients only. `tools/gen_logo.py` writes the icon (heavier orbit and bigger satellites below 48 px),
    `assets/` the SVG + PNG; the title bar draws the same shapes (`shell.cpp` `app_mark`).
21. No background tile behind the logo (user's request, 2026-12-04): the mark alone on transparency, fitted to the
    frame by its bounding box. A pure white mark vanishes on a white desktop, so the icon / SVG / PNG give it a soft
    dark shadow (a dark edge at 16 px, a soft drop shadow at 256 px); the title bar draws it without shadow, light in
    the dark theme and dark gray in the light theme.
22. The sidebar and the side panel can't be hidden any more (user's request, 2026-12-04; the side panel can again since
    decision 79): no View items, hotkeys or
    title-bar toggles; only resizing. Old `ShowLeft` / `ShowRight` layout lines are ignored.
23. No "Default" model / effort anywhere (user's request, 2026-12-04): a session always names its model and level,
    so the user sees what runs and Claude Code isn't left to its own default (it falls back through remote / org
    settings). Per-provider defaults live in Settings → Models (Opus 5.5 / Gemini 4 Neon / Claude Code `opus`, all
    High); the old global DefaultModel / DefaultEffort migrate into it. Pickers that inherit a value (account,
    project) show the inherited model / level by name and offer "Follow …" to go back to it.
24. Overlay scrollbars and hover light-up (user's request, 2026-12-04; §12): scrollbars take no space and show only
    while their area is hovered / scrolled; hovered items light up their text instead of drawing a box. Both are done
    once, by ImGui context hooks over every window, rather than per widget: stock widgets (menus, combos, tabs, tree
    nodes) get it without wrappers. Cost: the hover pass rescans the hovered window's vertices once per frame.
25. Agents manage the app through the `ade` MCP server (user's request, 2026-12-04), not through new native tools:
    one implementation reaches native sessions and harnesses alike (Claude Code / Codex can start a Gemini chat and
    the other way round). "Subagents" there are real chats (own tab, transcript, account, permission prompts) rather
    than the in-loop `task` tool, which stays for quick read-only subtasks. The caller is identified by a per-session
    token so the server can refuse anything that would give work more authority than the caller has.
26. Blank sessions vanish when left (user's request, 2026-12-04; §13): "New chat" creates the session file at
    once, so empty "Untitled" rows used to pile up. `state_close_session` deletes the file of a blank session, and
    a frame hook closes the previously active session once another one becomes active. Pinned or renamed sessions
    and chats whose scratch folder exists are kept (the user put something there).
27. Agent worktrees (user's request, 2026-12-04): in git projects agents make code changes in their own worktree
    (`.overseer/worktrees/<name>`, branch cut from dev, else main / master) so the user's checkout is never touched.
    Done as a prompt rule the agent carries out with git (the app only finds the base branch), so own-loop and
    harness agents behave the same; merging, pushing and removing worktrees stay with the user.
28. Prompt attachments (user's request, 2026-12-04; §12 Composer): picker, paste and drag & drop all fill one list
    of chips. Long pasted text becomes an attachment (as in other coding agents) so the prompt stays readable; an
    attached text file is a named text part rather than a new part kind, so every adapter and the ACP prompt send
    it unchanged and old builds still read the sessions. Drops use `WM_DROPFILES` (no OLE drop target: no hover
    feedback, but no COM object to implement). Files we can't send as content go as their path, so an agent with
    tools can still open them.
29. Queued prompts can be removed or sent now (user's request, 2026-12-04; §6, §12): messages sent while a turn runs
    used to be invisible ("2 queued") and only Stop could drop them, all at once. "Send now" interrupts the running
    turn and runs the message next rather than injecting it mid-turn: the same path works for native sessions and
    harnesses (ACP runs one prompt at a time), and the interrupted reply stays in the transcript as cancelled.
30. Permission prompts are Allow / Deny only (user's request, 2026-12-04): no "Always allow" (it added rules
    behind the user's back); Full mode is the way to stop being asked, and standing exceptions are rules in
    Settings → Permissions. Switching the mode applies right away: own loop per tool call (subagents follow their
    parent), harness agents get session/set_mode mid-turn (before the answer to a prompt shown meanwhile), and a
    switch to Full allows the prompt on screen and every later one, even when the agent has no full-access mode.
31. One Overseer per data folder (`app/single_instance.cpp`): CEF allows one process per cache folder, and a
    second launch made the running one open a stock Chrome window (CEF's default for
    `on_already_running_app_relaunch`). A second launch now brings the running window to the front and exits
    before it creates a window or loads state. A browser `lockfile` held by another process (a build without this
    check, or the same folder under another path spelling) is resolved to that process's window through Restart
    Manager and handled the same way. The CEF callback also activates our window, as a backstop. A dev build (the
    exe runs from a simpbuild build folder: `.sb_log` beside it, which packages never contain) may run beside an
    installed one (user's request, 2026-12-04): its own browser profile `<data>\browser-dev`, `cef-dev.log` and
    instance slot, title "Overseer (dev)"; settings, accounts and sessions stay shared, so the copy that saves a
    file last wins.
32. Vertex AI through the Gemini adapter (2026-12-04): Vertex serves the same request / SSE format, but under
    `/v1beta1/publishers/google/models/...` instead of AI Studio's `/v1beta/models/...` (where it returns an HTML
    404). The version prefix moved into the base URL: `ProviderAdapter::resolve_base` adds `/v1beta1/publishers/google`
    for `*aiplatform*.googleapis.com` hosts (API key = express mode; a `.../projects/P/locations/L` path gets
    `/publishers/google`) and `/v1beta` otherwise, unless the path already names one. Paths are `/models/...`.
    Vertex takes an API key only for generate / stream / countTokens, on the global and the `.rep` hosts alike
    (listing or getting publisher models answers 401 "API keys are not supported by this API", which it also
    answers for an invalid key). Each endpoint offers its own models (Gemini 4 only on `aiplatform.us.rep`, 3.1 Pro
    only on the global host, checked 2026-12-04), so the adapter's `model_probe` makes the model refresh a free
    countTokens call per current table row: 2xx = listed, 404 = not offered there.
33. Background tasks visible, stoppable and self-reporting (user's request, 2026-12-04; §6, §12): the agent learns
    that a background shell ended from the app instead of polling `shell_output` (each poll is a paid request).
    The report waits for a point where a user-role message is valid anyway (after tool results, or a new user
    message) instead of interrupting a streaming reply, and only an idle session gets a turn of its own. A stop by
    the user starts no turn (the user is already in charge; the agent hears at its next turn). The report is a
    flagged text part rather than a new part kind, so every adapter sends it unchanged and old builds still read
    the sessions.
34. Instant AI chat titles and per-session drafts (user's request, 2026-12-04; §6 Titles, §12 Composer): sessions
    stayed "Untitled" until the whole first reply had streamed. The title is now set when the prompt is sent and a
    fast model is asked for a name in parallel with the turn, on the session's own account (no hidden account
    choice; Claude Code through the unmodified `claude` in print mode, which §1 allows). The provisional title is the
    fallback whenever no model answers. Composer drafts are swapped on session switches rather than kept as one
    buffer per open tab, so sessions opened from the sidebar keep theirs too.
35. Peregrine bundled for reverse engineering (user's request, 2026-12-04; §9, §11): the pinned release
    `peregrine-cli.exe` (downloaded + SHA-256 checked like rg / fd, not built from source: no second toolchain step,
    and the user's local build can still be shipped with `ADE_PEREGRINE_EXE`). Its MCP server goes through a
    gateway of four tools instead of being a plain MCP server: as one, its 129 schemas would cost ~25k tokens on
    every request of every chat, and the native loop has no deferred tool loading (a session keeps one tool list for
    prompt caching; ACP fixes a harness session's MCP servers at session/new). The cost is that models see `{tool,
    args}` plus a `help` call instead of exact schemas; the tool descriptions name the common commands and wrong-tool
    calls get the right name back. Splitting by what a command may change (query / edit / export) lets permission
    modes and rules keep working by tool name; for that, the loop now trusts the hints of our own in-process servers
    (read-only / `MCP_TOOL_EDITS`), never configured servers' annotations. Agents' Peregrine edits land in the same
    databases as the user's Peregrine GUI (except scratch runs), so the user can open the binary there and see them.
36. Undo for archiving (user's request, 2026-12-04; §12): archiving a chat from the panel (hover button or context
    menu) shows an in-app toast (`app/toast.h`: bottom center, one at a time, 8 s, held while hovered) with Undo and
    Ctrl+Z, restoring the previous flags (a pinned chat is pinned again). Archiving through the ade MCP (`chat_update`)
    shows none: the agent did it, not the user.
37. Harness agents give their memory back (user's request, 2026-12-04; §1, §6): one Claude Code agent costs
    ~0.6-0.8 GB (claude.exe ~430-650 MB private, its fixed part ~450 MB; the Node adapter ~95 MB; npx + cmd.exe
    beside it ~75 MB). (1) Once npx has the adapter in its cache, detection runs one `npx -y --package=<pkg> -- node
    -e 0` (npx installs a newer version there, as it would on each start; ~1 s) and starts `node <cached bin
    script>`: npx and cmd.exe no longer stay alive beside every agent. `node` is the exe `node -p process.execPath`
    names (when it's an existing absolute .exe): a version manager's shim on PATH (nvm for Windows' `.nodejs\node.exe`
    starts the real node as its child, plus a conhost) would otherwise stay beside every agent. Not the adapter's standalone release: its
    exe (Bun, 119 MB, with a 416 MB claude.exe) measured 150 MB private against Node's ~95 MB. (2) An open harness
    chat with no activity on either side (sends, the agent's own updates, typing in the composer) for 30 minutes, or
    archived and quiet for a minute, has its agent ended between turns (`sess_release_agent`, PM_RELEASE on the
    worker); the next prompt starts it again and continues through session/load, as after a restart. Deleted /
    closed chats already ended theirs. The adapter tells only JetBrains AIR clients about background tasks, so an
    agent whose job still runs a shell (bash / sh / zsh / fish / powershell / pwsh) is kept and asked again in 5
    minutes; background subagents keep the prompt turn open for non-AIR clients, so they count as a running turn.
    An agent without loadSession is kept too (it would go on from a recap only).
38. Chat text selection by layout position (user's request, 2026-12-04): the transcript is custom-drawn, so
    selection is two points in the list's content space and a glyph is selected when it lies between them in
    reading order; the copied text is rebuilt from what was drawn (wrapped lines joined with a space, code lines
    and paragraphs with newlines, table cells with tabs) rather than mapped back to the markdown source. Copying
    lays out every message in the selection's range for one frame (off-screen text included), so a selection
    longer than the view copies whole.
39. Agents split parallelizable work across subagents on their own (user's request, 2026-12-04): the preamble and
    the `task` description now tell the agent to hand independent pieces (a feature spanning separate files,
    independent fixes, broad investigations) to several `task` calls in one message, each with its own files and
    the shared interfaces spelled out, and to build / test / integrate itself afterwards. This replaces "task for
    quick read-only subtasks" from decision 25; chat tabs remain for other models / accounts, second opinions and
    work the user should follow. Parallel subagents share one working tree: edits are already serialized under the
    root's `cp_lock`, so the remaining collisions (two agents on one file, parallel builds in one build folder, git
    commands on the shared checkout) are prevented by prompt rules in the subagent preamble rather than by
    per-subagent worktrees (which would leave merging to the model). `TASK_PAR_MAX` 3 → 4 (the parallel-runner cap).
    Harness agents get the same advice as a "Parallel work" section in the appended instructions (their own
    subagent tool, else `mcp__ade__chat_new`).
40. Tool calls in a row fold into one group row (user's request, 2026-12-04): long agent turns were a wall of tool
    rows. A run is two or more calls with only results, empty text or thinking between them (`llm/tool_runs.h`),
    found across messages and into the live stream by a sequence number per part (transcript part index, then the
    live blocks; `app/chat_runs.cpp`). Collapsed by default: status (spinner while any member runs), call count, the
    running call or the tool names; open, the members follow indented. The expand key hashes the first call's id,
    so it survives the live stream's commit; toggling re-measures every message since members span messages.
41. Image attachments get previews (user's request, 2026-12-04): WIC decodes the base64 data on one worker thread
    (MTA) to BGRA scaled to a power-of-two edge bucket (64 .. 4096) of the size it is drawn at; the UI thread
    uploads it to an immutable D3D11 texture. Cache: 48 LRU slots keyed by the data's address + a hash of its first
    512 bytes and the bucket (a moved strpool only costs a re-decode), released after 60 s unused. While a size
    decodes, a ready decode of the same image at another size is shown. Messages measured off screen only look
    the cache up, so opening a long session decodes just what is drawn. The viewer copies the data (the
    transcript may change under it).
42. Closing a chat tab doesn't stop its turn; archiving closes the tab (user's request, 2026-12-04; §12): the tab
    close used to `sess_close` the session, which stops the turn. Now a busy session only loses its tab and runs on as
    an open session (badges, notifications, the ade MCP chat tools see it as before); a frame hook closes it once
    `sess_busy` turns false, so nothing stays in memory for chats nobody shows. The active index never points at
    such a session. Archiving (panel or `chat_update`, except an agent archiving its own chat) closes the tab the
    same way; the panel's Undo gives the tab back (active again if it was). `chat_wait` on a chat whose tab was
    closed reports it closed once done; `chat_read` reads its file.
43. Security review (user's request, 2026-12-04): threat model = a prompt-injected model, a hostile repo (cloned
    or extracted), hostile web pages / MCP servers / child output; the user's mode and rules must hold against
    them. Changes: paths are confined with links followed (§6), shell rules parse `$'…'`, cmd syntax and
    redirections, protected config names ask, read rules hide walk entries; bare program names never come from the
    current folder and children get `NoDefaultCurrentDirectoryInExePath` (§9); credentials never follow a
    cross-site redirect and error text is redacted (§3); browser tabs carry an access level, agents stay in their
    project's profile and tabs, `file:` only inside their folders (§8); ade app tools check reach before reading /
    stopping / reconfiguring other chats and before creating projects or rewriting instructions (§9); configured
    MCP servers can't pose as `ade` / `peregrine`; peregrine's `query` refuses every output-path form; the pipe has
    an integrity label; `git status` for the prompt runs with `core.fsmonitor=false`; "Open file" in Changes only
    reveals runnable types; WIC decodes only PNG / JPEG / GIF / WebP; dev hooks that answer prompts need
    `--data-dir`; DLLs load only from the exe folder / System32; ade.dll is built with Control Flow Guard;
    parsers got depth / work caps (markdown links and code spans, snapshot text, JSON numbers / ids, SSE cut
    lines, diff hash collisions). Open design questions are listed in PLAN.md ("Security follow-ups").
44. No commit attribution (user's request, 2026-12-04): Claude Code injects its own "Co-Authored-By" / "Generated
    with" lines and defers to the user's instructions, so the harness instructions get a fixed "Commits" section
    saying never to add attribution to commits or PRs (and that this rule wins over system-supplied ones); the own
    loop's preamble has the same rule.
45. Suggested replies as a text block, not a tool (user's request, 2026-12-04; §7, §12): the agent ends its last
    message with `<suggested-replies>` lines and the app turns them into reply buttons. A trailing text block works
    the same for every backend (own loop and all harnesses: no MCP tool to wire per harness, no extra round trip),
    survives in the transcript (buttons come back on reopen) and degrades to visible text if malformed. Only a
    block that starts a line and ends the message counts, so examples inside a message stay text. The rule is part
    of the app's prompt, not the overridable preamble: the UI depends on the format; it asks for 1–4 actionable
    replies (never do-nothing fillers that just burn a turn if clicked), and `suggest_parse` drops generic no-op
    phrases as a backstop. Subagents are told not to add one and their result has it cut.
46. Chat links (user's request, 2026-12-04): a click opens http:// / https:// / mailto: with the shell and local
    file paths (file: URLs, drive paths, paths relative to the chat's folder; "#L12" / ":12" dropped) by type: images
    in the image viewer, files whose "open" runs code only selected in Explorer (`ui_open_file`, shared with the
    Changes panel). Ctrl+click on an http(s):// link (markdown links and PR bar links) opens it in a new user tab in
    the integrated Browser panel (`ui_open_url_in_browser`, active session's profile, focuses the Browser panel).
    Other schemes and UNC / device paths stay refused (protocol handlers, NTLM). `text/link_target`.
    Web links must pass libzcomms' `url_web_safe` (mailto: the same character rules; non-ASCII is passed on as %XX)
    so nothing a browser's or mail program's command line splits on reaches the shell (decision 48).
47. Close to tray and a quit question (user's request, 2026-12-04; §12): quitting runs `sess_close` on every open
    session, which stops running turns and drops queued messages, and used to happen without a word. Now quitting
    asks while agents run, and an opt-in setting makes the X hide the window to the tray so turns go on. The icon
    exists only while the window is hidden (no clutter otherwise); scripted runs (`--shot` / `--exit-after`) never
    go to the tray.
48. Shared code from libzcomms (user's request, 2026-12-04; §3, §14): the code peregrine-decomp, sane-win-term,
    lw-github-gui and this app each carried a copy of now comes from the `third_party/libzcomms` submodule (zc_core,
    zc_text, zc_fs, zc_ui; ImGui stays ours, so zc_ui builds against our `IMGUI_USE_WCHAR32` target). Settings from
    the library's migration guide keep behaviour: `_trunc` UTF-8 / UTF-16 converters, the transcript pool's
    `max_len`, BGRA device, `DPI_TRUST_PARAMS`, Alt+Space suppressed, `is_user_input(msg, true)`, every spawn
    site's `search = PROC_SEARCH_SYSTEM` (bare program names never from the current directory), the user agent
    `multi-acc-ade/0.1`, `caller_method = "ade/caller"` on our MCP servers. The security fixes of decision 43 that
    landed here after the library was extracted were ported to it first (JSON caps, proc search / child env, cmd
    quoting, job query, `MCP_TOOL_EDITS`); ADE's own `test_sec_*` tests stay and run against the library. ADE keeps
    OAuth, the MCP client / hub / gateway and box glyphs (the library dropped term / pty: they are sane-win-term's,
    and we use its library since decision 49).
    Security sync (2026-12-05, libzcomms f046fe9): ADE's own `path_runs_when_opened` list is gone; `ui_open_file`
    uses `path_opens_as_program`, which also refuses `.{CLSID}` names (x.{3050f4d8-…} ran as an HTA), disk images,
    legacy / macro Office files and names without an extension (those are selected in Explorer with their own
    message instead of being opened). Every shell open goes through `zc/shellopen.h` with a check in front:
    folders with `shell_explore` (`ui_open_folder`, `path_abs_safe`), web pages / links with `url_web_safe`
    (`ui_open_url`, `link_target`), the OAuth sign-in URL with `SHELL_OPEN_WIPE`. A portable ini must pass
    `filetrust_portable_check` (§13). The terminal is sane-win-term's library (decision 49): its OSC cwd and link
    checks are its own; links it opens pass `url_web_safe` and go through `shell_open`.
    Process hardening: not `harden_dll_search` (System32 only; CEF's dlls sit next to the exe, so ADE keeps
    `LOAD_LIBRARY_SEARCH_DEFAULT_DIRS`) and only the part of `harden_process` CEF's browser process tolerates:
    no low-label images, no remote images (unless the exe itself runs from a share), no extension points. Not
    `HARDEN_PREFER_SYSTEM32`: CEF ships d3dcompiler_47.dll and vulkan-1.dll, which System32 also has. Not the
    process / thread DACLs: crash dumps, debuggers and Chromium / harness helpers may open the browser process.
    CEF subprocesses keep Chromium's own policies (nothing is applied before `cef_execute_process`).
49. The terminal panel is sane-win-term as a library (user's request, 2026-12-05; §13 "Terminal panel as built"):
    git submodule `third_party/sane-win-term`, required via `require sane_term third_party/sane-win-term` after our `imgui` and
    libzcomms targets (one ImGui, one libzcomms: both submodules on the same libzcomms commit). Our copied
    `src/term`, `src/pty`, shell detection, term view / tabs / key hook and their tests are gone; sane-win-term's own
    tests cover them. Choices (its `docs/EMBEDDING.md`): its own `sane-term.ini` in our config folder; its
    `dispatch_message` for every message; our shortcuts win (`Host.host_key`: Ctrl+, Ctrl+J, Ctrl+`); admin tabs
    through `sane-term-broker.exe` shipped next to Overseer.exe (no ADE / CEF code runs elevated); its floating
    settings window and 32 px strip for now. Added to the library for us: `Host.host_key`, `Host.work_dir` (new
    tabs in the active project) and scripting calls for the `ADE_TERM_*` dev drivers. The default shell is now the
    terminal's setting (cmd until chosen in its settings), no longer Git Bash / our agent-shell override.
50. Slash command arguments autocomplete (user's request, 2026-12-05; §12): after "/account ", "/model ",
    "/effort ", "/mode " the composer popup lists the values (`sessui_slash_args`: the session's enabled accounts,
    the account's catalog models, the model's effort levels, the modes; the current one marked), filtered by
    prefix of the value or label, then by word start ("opus" → "Opus 5.5"). Up / Down pick, Tab completes,
    Enter / click applies (a command name only completes). Typed arguments resolve the same way
    (`slash_arg_pick`: the unique best match), so "/effort h" works without the popup; an ambiguous model is an
    error, an unknown id without spaces is still taken as-is. `/account` switches like the account dropdown
    (`state_switch_account`).
51. "Run" on shell code blocks types the block into a new terminal tab of its shell (user's request, 2026-12-05;
    §13 "Terminal panel as built") rather than running a script file or `-Command` line: it runs as if the user
    typed it (history, the shell's profile, continuation prompts, no execution-policy or quoting issues), and the
    tab stays open at the prompt. Model output is untrusted, so what is typed must be what was shown
    (`shell/run_code.h`): blocks with control characters (escape sequences, Ctrl keys, C1) or invisible formatting
    (bidi overrides / isolates, zero-width, BOM) are refused with a toast, tabs become spaces (Tab would complete),
    16 KB max; no button while the fence is still streaming. `console` / `shellsession` blocks (prompts + output)
    get no button. Bash needs Git Bash (no fallback to WSL or the default shell: a toast says so).
52. Pull request CI watch (user's request, 2026-12-05; §6, §12): when an agent opens a pull request the app polls
    its checks with the user's `gh` and tells the agent the result in a turn, so the agent asks to merge (passed) or
    to fix (failed); a card asks once per pull request whether failures are fixed without asking. Detection is by
    tool call + PR URL in its result, not by an MCP tool the agent must call: it works for every backend unchanged
    and needs no prompt change. The app polls (not the agent: no tokens while CI runs, no `sleep` loops in a turn)
    and only with `gh` (no GitHub token of ours: `gh` keeps its own login). Auto-fix is capped at 3 failing rounds
    in a row so a broken CI can't burn tokens forever. Watches live in memory with the session (like background
    shells); a reopened session doesn't resume them. `/watch` adds pull requests the agent didn't open.
53. Moving sessions between projects (user's request, 2026-12-05): drag a session row onto another group in the
    Projects panel, its menu's *Move to*, or the ade MCP's `chat_update` `project` (`chats` = the Chats group).
    `state_move_session` → `sess_move`: the JSONL file moves to `sessions\<project>\` under the same id
    (`session_move`: never over an existing file, header's `project` rewritten, file time kept, a few 50 ms retries
    while a scanner holds a fresh file), and what was tied to the old folder is deleted: the frozen `prompt.txt`
    (it names the folders; the next turn builds a new one, one cache miss) and the harness's `harness.txt` (the
    agent's own session belongs to the old working folder; the next turn starts a new one with a recap).
    Checkpoints stay keyed by session id (a rewind still restores files where they were changed). A chat's scratch
    folder isn't moved or deleted: moving the chat back finds it again. An open session must be idle (a running
    turn's tools, shell and harness process use the old folder): it is closed and reopened in the same tab; its
    composer draft and agent-started-chat links (`ade_spawn_moved`) follow. The MCP move needs the same authority
    as giving the chat its mode in the target (`delegate_allowed`), on a chat the caller may read; an agent can't
    move its own chat (it is running).
54. Harness scans refresh PATH (user report, 2026-12-05; §11): the app keeps the PATH it was started with, so a CLI
    installed later (agy into `%LOCALAPPDATA%\agy\bin`) read "not installed" while a new terminal found it. Each scan
    appends the registry's machine + user Path entries the process lacks (expanded); entries the launching shell
    added stay, and agents started afterwards inherit the merged PATH.
55. Subagents and background work are visible (user's request, 2026-12-05; §6, §12): a chat's subagents (its `task`
    calls' inner agents and the chats its agent started with `chat_new`) nest under it in the sidebar, a "N subagents
    working" bar above the composer unfolds into the list, and a side-panel tab "Tasks" (between Changes and
    Terminal: tabs sort by title) gathers every open chat's background shells and subagents. A task subagent opens
    as a read-only view of its transcript inside the Chat panel rather than as a tab of its own: it is ephemeral
    (no session file), its prompts already surface on the parent, and the way back is one click / Esc. Harness
    agents' own subagents (Claude Code's Agent tool) aren't listed: ACP reports them only as tool calls.
56. The ade app tools cover what the GUI does for chats and projects (user's request, 2026-12-05; §9). Authority,
    beyond decision 25's rules: `chat_delete` only for chats the caller started (else full mode), never its own
    chat or a running one. `chat_rewind` / `chat_retry` / `chat_compact` / queue changes / stopping a task need
    `chat_send`'s authority; a rewind that restores files is checked at auto-edit or more. Attachment paths, each
    file a rewind restores, the reverted file and `open_file` must lie inside the caller's folders, links followed
    (`ade_in_caller_folders`), unless it is in full mode. UNC / device paths are refused before any file access
    (NTLM). `chat_changes_revert` is `MCP_TOOL_EDITS` (asks in ask mode, never in plan mode). Reading a chat isn't
    reading the files it touched: another chat's diffs only cover files inside the caller's folders (the rest are
    listed without content), and outside full mode. `open_file` never runs a program: an allowlist of document /
    source / image types (`show_file_kind`), checked again on the real path (links, 8.3 names), which is what gets
    opened. Images are shown in our own viewer. HTML / SVG / CSV / project files are left out (scripts, formulas,
    IDE builds). Full mode is needed to turn worktrees off (global or per project) and to add or remove project
    folders: removing one can make the caller cover the project. A project's `instructions_file` (setting or
    clearing) follows the saved instructions' rule, and the file must lie in both folders. `project_remove` drops
    the project's settings, so it needs the caller to cover the project (or full mode), and never removes the
    caller's own project. `settings_get tools` never starts the version probes (they run programs).
57. Instructions-changed note as an app note (user's report, 2026-12-05; §7): it showed as the user's own text and
    came back after every restart (the session compared against its start), and harness agents started fresh got
    it on top of current instructions. Now a `PF_APP_NOTE` part (older files flagged on open); native sessions
    compare against the transcript's newest note (else the frozen prompt), harness sessions against what the
    running agent has, and a starting agent gets none.
58. Initial & runtime token savings (user's request, 2026-12-05; §6, §7, §9):
    - **ade MCP gateway** (`mcp/local_gateway.*`, `app/ade_mcp.cpp`): collapses all 43/44 `ade` commands into 4
      native tools (`help`, `query` [RO], `browser` [allowed by default rule `allow mcp__ade__browser`, omits
      `browser_eval`], `act`) plus harness-only top-level `ask_user` (30–32 KB → 2.1–3.4 KB; dev scripts still accept
      raw command names).
    - **Opt-in Peregrine** (`Config.peregrine`, default off, `[General] Peregrine`, Settings → MCP servers,
      `mcp_hub_remove_local`): saves ~2.7–3.1 KB on non-RE chats; `ADE_PEREGRINE` still enables it.
    - **Prompt-cache fixes**: volatile session info (date, live git status, scratch-chat folder) moved to
      `RequestOpts.system_dynamic` (after Anthropic's `system_rest` cache breakpoint and at the end of OpenAI /
      Gemini / compat system text; `chats_instructions` made session-independent); Anthropic places its system
      breakpoint on `system_rest` (else `system_cached`); subagents keep `task` in `specs` (refused at runtime) so
      `tools + system` hits the parent's cache; OpenAI `prompt_cache_key` keys on project id (`ade:<project>`).
    - **Prompt / tool tightening**: deduplicated `PREAMBLE` (conditional browser / peregrine lines), compressed
      worktree / suggest / harness rules (plus `@import` dedup in `harness_prompt.cpp`), omitted paths from
      `skills_index_text` (160 B desc cap, 8 KB total cap), tightened all 15 native tool specs (~13.5 KB → 8.1 KB).
    - **TOON & file-tool output savings**: pure `text/json2toon.*` (savings gate: emits TOON if ≥ 15% smaller than
      minified JSON, else minified JSON when smaller) applied to external MCP results (`mcp/client.cpp`), gateway
      help schemas (`mcp/gateway.cpp`, `app/ade_mcp.cpp`), `web_fetch` JSON / NDJSON (`raw: true` bypass), and
      `browser_eval` (`browser/cdp_results.cpp`); `grep` content mode groups matches by file (`--heading`); `read`
      uses unpadded `%llu\t` line numbers.
59. Self-update via `libextupdate` (`third_party/libextupdate` submodule, 2026-12-05; `app/update.*`): checks GitHub
    releases of `0xrsp/Overseer` (`SHA256SUMS.txt` + `Overseer-{version}-win-x64.zip`, generated by `tools/package.ps1`
    with `__pycache__` / `*.pyc` excluded). Linked into `ade` (`Overseer.dll`)
    only, reusing `libzcomms`, with `/DELAYLOAD:version.dll` in `simpbuild.sb`. `update_init` runs in the browser
    process path of `app_main` before `instance_claim` (never in CEF subprocesses or `--mcp-bridge`) so relaunches
    wait for the old instance and pending next-start updates apply before claiming the lock; `update_shutdown` runs
    last after `HOOK_SHUTDOWN`. Startup checks run after the Setup wizard closes when `[General] CheckUpdates` (default
    on) is set, never popping an error modal on silent checks; manual checks (`Help → Check for updates…`, Settings →
    About; the startup toggle lives there too) pass `EXTUP_CHECK_IGNORE_SKIP`, and `SkipUpdateTag` updates live via `extup_set_skip_tag`.
    "Restart now" goes through `quit_request` and restores the previous schedule if the user cancels the running-agents
    quit prompt.
60. Header tasks dropdown and harness subagent / background-task detection (user's request, 2026-12-05; §6, §12):
    - Replaced the right side-panel `Tasks` tab with a frameless title-bar indicator to the left of the minimize /
      maximize / close caption controls (`N running tasks` with pulsing dot + chevron when active, `N finished tasks` +
      chevron when finished items remain, `No running tasks` with no chevron when empty; registered in `TitleHot` when
      clickable).
      Clicking toggles an anchored dropdown listing items grouped by type (`Commands`, `Subagents`, `Agent chats`,
      running first); clicking a command opens one unified floating live detail dialog (also used by `chat_bgjobs.cpp`),
      and clicking a subagent or agent chat opens it (`subs_open`).
    - Harness subagent & background-task visibility: `acp_client` advertises ACP RFD `clientCapabilities.subagents: {}`,
      `acp_update` decodes `subagent_update` (`ACP_UPD_SUBAGENT`), `acp_fs` resolves child-session paths within the root
      session's folders, and `harness_events` routes live child updates into `SubRun` entries exposed by `sess_subagents` /
      `sess_subagent_lock` (and keeps idle harnesses alive while an RFD subagent runs). For harnesses without RFD
      (`agy acp`, `codex-acp`, and Claude background `Bash`), pure `agent/harness_tasks.*` detects `invoke_subagent` /
      `manage_subagents` / `swarm` / `Agent` / `Task` / `spawn_agent` workers and background shells (`run_in_background`,
      `run_command` background tasks, `TaskStop` / `TaskOutput` / `manage_task` / `<task-notification>`), merging
      read-only harness background tasks (`BgJobInfo.external`, live log file tailing) into `sess_bg_list` / `sess_bg_detail`.
    - Fixed subagent/task bugs: `ade_spawn_deleted` cleans deleted chats from `s_spawned` and `subagents.cpp` checks
      `sess_busy` and skips missing chats; `ade_spawn_note` records only after `ade_send_to` succeeds and evicts oldest;
      `chat_subagents` defers `subs_open` past `chat_session_end()`; `run_shell_kill` marks ended before `proc_kill` (no
      spurious `BGE_EXIT` race); `bgjob_started` wakes the UI (`BGE_STARTED`); guarded duration subtraction against
      underflow; fixed `chat_tasks` `"stopped by the user"` label; `sess_rewind` prunes orphaned finished `subruns`.
61. Built-in pop-out text / Markdown editor (user's request, 2026-12-05; `text/editor_files.*`, `text/text_edit.*`,
    `text/vim_mode.*`, `app/editor_view.*`, `app/editor_window.*`): text, Markdown, data (`json`, `xml`, `yaml`,
    `toml`, `csv`, `ini`, ...) and source files open in a native pop-out Win32 multi-tab window (`WS_OVERLAPPEDWINDOW`,
    secondary DXGI swapchain on the shared `ID3D11Device`, secondary `ImGuiContext` sharing the main `ImFontAtlas`);
    images stay in the image viewer and binary / office / media / unknown files still fall back to the external OS
    handler (`ui_open_file_external`). Pure UTF-8 `TextBuf` (BOM / CRLF preservation, undo coalescing & groups, smart
    home, auto-indent, multi-line indent/move/delete/comment, VS Code whole-line copy/cut/paste, bracket matching,
    find/replace), pure `VimState` modal engine (Normal / Insert / Visual / Visual-Line / `:` command / `/` `?`
    search, counts, motions, text objects, dot repeat), virtualized syntax-highlighted canvas with word wrap, and a
    Markdown switcher (`Raw`, read-only `Preview`, and draggable `Split` with middle-of-viewport bidirectional
    block-anchor scroll sync via `MdBlock.src_line`/`src_end_line` and `text/md_sync.*`). Persisted in
    `[General] EditorVim`, `EditorMdMode`, `EditorWordWrap` and `[EditorWindow]`; `md_links` and MCP `open_file`
    jump straight to `#L` / `:line`.
62. AI chat titles for Codex and Antigravity (`agent/title.cpp`, 2026-12-05; §6): extracted `run_cli` / `prepare_cli` /
    `build_combined_prompt` and added `ask_codex` (`codex exec --skip-git-repo-check --ephemeral --sandbox read-only
    --model gpt-5.4-mini -o <file> -`, `CODEX_HOME`, fallback to the session model or default) and `ask_agy` (`agy
    --sandbox --model gemini-4-hydrogen --effort low --disable-slash-commands --output-format text --print=...`,
    fallback to the session model or default). Both run in `<data>\harness-title` and join `sess_close` via `title_stop`.
63. `/review` PR review + auto-fix command and `/fix` alias for `/watch` (user's request, 2026-12-05; §6, §12):
    `SLASH_FIX` aliases `/watch`, and `prwatch_parse_target` accepts an optional leading `pr` word so `/watch pr 12` and
    `/fix pr 12` work alongside `/review pr 12`. `SLASH_REVIEW` (`app/session_ui_slash.*`, `app/session_ui_cmds.cpp`,
    `app/session_ui.cpp`, pure `prwatch_parse_review` / `prwatch_review_prompt` in `agent/prwatch_parse.cpp`, and
    `sess_pr_review` in `agent/session.cpp`) accepts the same github.com targets plus optional trailing focus notes,
    runs via the normal `PM_SEND` path so it works identically on native loop and harness backends (and queues cleanly),
    and carries `PendingMsg.watch_after` so `loop_watch_prs` automatically starts watching the PR's CI only after the
    review turn finishes normally (avoiding stale CI notifications for the pre-review commit).
64. Overseer skills and Peregrine hints for ACP harnesses (user's request, 2026-12-06; §6, §7, §9, §10):
    - `skills_scan_ade` scans only Overseer-specific skill folders (`<exe>\skills`, `<config>\skills`, per-root
      `.ade\skills`) so `~/.claude/skills`, `~/.agents/skills` and `~/.gemini/skills` that harnesses load themselves
      are never duplicated; `skills_index_text(..., with_paths = true)` formats `- name (<dir>/SKILL.md): desc` so
      harnesses without the native `skill` tool read `SKILL.md` directly (`windows-from-bash` kept for Claude Code only,
      `ade-browser-testing` gated on the browser, `peregrine` gated on Peregrine availability, and project-native
      `.claude` / `.agents` / `.gemini` overrides respected).
    - `AcpOpts.ro_roots` lets `fs/read_text_file` read Overseer skill folders while `fs/write_text_file` still refuses
      writes outside session roots; `AcpOpts.path_prepend` puts `<exe>\bin` (`peregrine-cli`, `rg`, `fd`, `jq`) on the
      harness process `PATH`.
    - `hprompt_instructions` adds `## Reverse engineering` whenever Peregrine is active or `peregrine-cli` is present,
      telling harnesses either to use `mcp__peregrine__*` (when enabled) or how to enable the opt-in server via `ade`
      `act` `settings_set {"peregrine": true}` / run `peregrine-cli` directly. `peregrine_mcp_sync()` registers the pipe
      immediately inside `settings_set`, and `harness_running` reconnects + `session/load`s idle reloadable harnesses
      when `hide_peregrine` changes between turns.
65. Files browser tab on the right sidebar (user's request, 2026-12-06; §12; `text/file_tree.*`, `app/files_panel.cpp`):
    - Registered as `PANEL(..., "Files", DOCK_RIGHT)`, sorting alphabetically between Changes and Terminal; `panel_icon`
      uses `ICON_FOLDER`, and `ade` MCP `panel_show` accepts `"files"`.
    - Tracks the active session's project roots (or chat scratch folder; falls back to a project picker when no session
      is active), refreshing automatically when the root, transcript message count, or session run state changes, plus
      manual Refresh (`F5`) and Collapse all. Directories load lazily on expand while preserving expanded folder paths
      across refreshes; multi-token search walks roots with `.git` / `node_modules` / `.overseer` / `.vs` / `__pycache__`
      skipped and reveals selected folders back into the tree.
    - Clicking opens files via the shared `ui_open_image` (`app/ui_widgets.h`, shared with `app/md_links.cpp`) or
      `ui_open_file` (built-in pop-out editor / safe external handler); rows and the context menu also support Attach
      to chat (`chat_attach_path`), Reveal in Explorer, Open in Terminal, and Copy path / relative path.
66. Language-aware smart auto-indent in the built-in text editor (user's request, 2026-12-06; `text/text_edit.*`,
    `text/vim_mode.cpp`, `app/editor_view.cpp`, `app/editor_window.cpp`): `TextBuf` carries `hl_lang` (set from
    `editor_lang_for_path` when opening a tab), enabling bounded comment/string/bracket-aware auto-indent on Enter,
    Ctrl+Enter, Ctrl+Shift+Enter, and Vim `o`/`O`/Insert Enter, plus electric dedent/alignment on typed `}`, `)`, `]`,
    Allman `{`, and `:` (`case`/`default`/`public`/`private`/`protected`). Splits `{|}`, `(|)`, `[|]` across three
    lines, tracks multi-line `(...)` headers so bodies/closers align with the statement start, indents and dedents
    unbraced C-family control headers (`if`/`else`/`for`/`while`/`do`) and `\` macro continuations, continues `/* * `
    block comments, and handles colon-indented blocks in Python and YAML while preserving plain-line indent for `HL_NONE`.
67. User message controls and Unsend (user's request, 2026-12-06; §12; `app/chat_message.cpp`, `app/session_ui.cpp`,
    `app/chat_rewind.cpp`, `app/chat_drafts.cpp`, `agent/session.cpp`):
    - User prompt messages now show a compact metadata row with the sent time (`ufmt_time`, `"%H:%M"`) and a Copy
      icon button (`ICON_COPY`) inside the bottom-right of the message bubble (or right-aligned below attachments for
      attachment-only messages); the most recent user prompt (`sui_last_prompt`, excluding compaction markers) also
      shows an icon-only Unsend button (`ICON_UNDO`, `U+E845`). When the message ends with a paragraph whose last line
      leaves room (`tail_w + gap + ctrl_w <= max_inner`), the controls sit inline on that last line instead of adding
      an extra row below.
    - Clicking Unsend extracts the message's text and attachments (`PART_IMAGE`, `PART_DOCUMENT`, named `PART_TEXT`),
      stops a running turn first if busy (`sess_stop` + `HOOK_FRAME` wait), confirms if checkpoints list modified files,
      truncates the transcript via `sess_rewind` (which also closes any running ACP harness, deletes `harness.txt`,
      resets `seen_rest`, recomputes `compact_due`, and clears auto-titles when rewound to 0 so the LLM never sees
      unsent messages), and restores the contents into the session's composer / draft (`chat_draft_restore`).
68. Extracted shared code editor + syntax highlighter to `libcodeedit` (`https://github.com/0xrsp/libcodeedit`,
    submodule `third_party/libcodeedit`, 2026-12-06): shared between Overseer and Peregrine (`ce_core` pure core:
    `ce/highlight.h` with `HlCache` incremental per-line state caching, `ce/text_edit.h` with `TextBuf` + diagnostic
    `TextMark`s + `TextSearch` + language-aware auto-indent, `ce/complete.h` identifier/keyword/hook autocomplete,
    `ce/vim_mode.h`, `ce/editor_files.h`; `ce_ui`: `ce/code_canvas.h` ImGui editor canvas). Overseer drops its copied
    `src/text/{highlight*,text_edit*,vim_mode*,editor_files*}` files, maps `#include "text/..."` consumers to `"ce/..."`,
    and embeds `CodeCanvas` inside `EditorView` (`app/editor_view.*`) while keeping Markdown preview/split sync,
    Find/Replace/Go-to bars, disk reload toast/banner, and the multi-tab native pop-out window (`app/editor_window.cpp`)
    application-side.
69. Automatic cleanup of stale project worktrees (user's request, 2026-12-06; §7; `project/worktrees_clean.cpp`,
    `app/worktree_clean_ui.*`): one-click **Auto clean up project worktrees** (Projects sidebar header `ICON_CLEAN`,
    File menu, Settings → Instructions → Worktrees, plus per-project **Clean up worktrees** in the project context
    menu) runs off the UI thread across all added projects (deduplicating repositories by normalized main worktree
    path and protecting the main worktree, locked worktrees, reparse points, and any folder matching / containing a
    registered project root). A linked worktree is removed only when: (1) its newest activity timestamp across the
    worktree root, `.git` pointer, and gitdir metadata (`HEAD`, `index`, `logs/HEAD`, `gitdir`, `commondir`) — read
    before running git — is at least 24 hours old; (2) it has no in-progress merge/rebase/cherry-pick/revert/bisect
    state and `git status --porcelain=v1 --ignore-submodules=none` is empty; and (3) every commit on `HEAD` is either
    reachable from a remote ref (`rev-list --count HEAD --not --remotes` == 0) or already an ancestor of the main
    checkout's `HEAD` / base branch (`dev` / `main` / `master`, excluding the worktree's own branch). Clean worktrees
    with initialized submodules retry with a single `--force` after re-verifying cleanliness; safe `git branch -d`
    (never `-D`, never `dev`/`main`/`master`) cleans merged local branches afterward, and a toast reports the counts.
70. Find in chat (`Ctrl+F`; user's request, 2026-12-06; §12, §13; `text/chat_search.*`, `app/chat_find.*`):
    - Pure `text/chat_search.*` searches plain/code text and parsed `MdDoc` leaf blocks in exact `md_draw` traversal
      order (concatenating inline spans per block with soft breaks as spaces so phrases crossing bold/code/link spans
      or wrapped lines match at exact block byte offsets, with UTF-8 case folding and whole-word boundaries).
    - `Ctrl+F` (and View → Find in chat…) opens a Material find bar above the message list (also in subagent views;
      prefilled from any single-line chat selection via `textsel_selected_line`) with live match counts, `Aa` (match
      case), `ab` (whole word), `Enter` / `Shift+Enter` and `F3` / `Shift+F3` navigation, and single-press `Esc` to
      close without reverting the remembered query.
    - Matches highlight beneath text in `md_flow` (bridging inline-code padding and coalescing the active match's
      border across adjacent spans) as well as tool/run headers, fold headers, notices and attachment chips; off-screen
      matches measure only the target message at `col_w` to scroll directly to the match's Y span while preserving the
      virtualized list's anchor stability.
71. Search all chats (`Ctrl+Shift+F`; user's request, 2026-12-06; §12, §13; `project/session_search.*`,
    `app/chat_search_ui.*`, `config/config.*`):
    - `Ctrl+Shift+F` (and View → Search all chats…, also routed through `terminal_panel`'s `host_key`) opens a
      Material cross-chat search dialog prefilled from any single-line chat selection or active `Ctrl+F` query.
    - **Include archived** (`Config.search_archived`, persisted as `[General] SearchArchived`) defaults to `true`;
      archived sessions show an `Archived` pill badge in the grouped results and are skipped before reading message
      bodies when unchecked.
    - Scanning runs on a persistent background worker thread cancelled via an atomic request generation counter on
      each edit; open tabs are snapshotted briefly under `sess_lock_read` (omitting base64 `data` / `opaque` blobs,
      including live `StreamAccum` blocks) while closed `.jsonl` files strip >10-byte `data` / `opaque` strings before
      JSON parsing so image-heavy transcripts scan in sub-millisecond time (superseded by the index, decision 78).
    - Selecting a result (`Enter` or click; middle-click opens a background tab) activates that session and calls
      `chat_find_open_at` to open the in-chat `Ctrl+F` bar anchored at that exact `ChatMatch`, auto-unfolding any
      folded `ChatRun` containing a matched tool call and scrolling the match into view.
72. Fast exit (user's request, 2026-12-06; §12; `app/main_gui.cpp`, `app/state.cpp`, `mcp/hub.cpp`): quitting
    could take seconds with chats open: every harness agent got its 1.5 s grace after stdin closed (`acp_close`),
    one session after another, then every stdio MCP server the same, while the window stayed up. Now the window
    hides first; sessions (`sess_close`), the MCP hub and Peregrine's idle children close side by side on
    `app_exit_work` threads (`mcp_clients_close` closes several clients in parallel), and the process ends when
    they're done or 3 s after the first started. Then `TerminateProcess` on ourselves: no ImGui / D3D / window
    teardown, no DLL detach, and the shutdown hooks that only freed memory are gone; the OS reclaims memory and
    handles, and closing our job handles kills whatever children are left.
73. No cost display; usage moves into the composer (user's request, 2026-12-06; §5; `app/chat_composer.cpp`,
    `app/chat_selectors.cpp`, `text/usage_fmt.*`): dollar amounts are gone from the status line, message footers,
    account rows / detail pane and the ade MCP (`settings_get`, `chat_read`); the estimates are still booked in
    `usage.ini`. The context fill is a ring labelled `ctx` after the permission-mode chip (closes clockwise from the top; warn at
    80 %, error at 95 %; hover for the details the status line had), and the closed account chip reads
    `<label>  5h ◔  week ◔`: the same rings per plan window (a model's weekly one too when it is the tighter), drawn
    into a slot `ui_begin_chip_combo` reserves; the exact percentages and resets are in the chip's tooltip, and the
    list keeps `<label> · <kind>` rows with usage hints. The status line keeps only
    API accounts' rate-limit headroom and session tokens. Plan refresh moved from the status line to
    `chat_selectors_begin` (the line is often hidden now).
74. Archiving asks about running background tasks (user's request, 2026-12-07; §12; pp/projects_panel.cpp,
    pp/state.cpp, gent/session.cpp): archiving closed the chat's tab, which closed an idle session and with it
    every background shell (gjobs_free, the harness agent's process tree), silently. Now a chat with tasks
    running (sess_bg_running: its own shells and the harness-reported ones) asks first: Stop and archive
    (sess_bg_stop_all now; harness-owned tasks end with the agent when the session closes), Archive, keep
    running (state_close_tab(keep_tasks): the session stays open without a tab until its turn and tasks are
    done, so their endings still reach the agent), or Cancel. Ending a harness agent ourselves
    (destroy) now marks the tasks it reported as killed, as ev_closed does when it exits on its own, so a
    kept session can't wait on a stale entry. Closing a tab and the ade MCP's chat_update archived are unchanged.
75. Scratchpad (user's request, 2026-12-07; §13; `app/scratchpad.cpp`, `app/shell.cpp`): View > Scratchpad opens
    a floating notepad window (DOCK_FLOATING panel; the View menu lists floating panels as toggles). Plain text,
    mono, word-wrapped, up to 4 MiB; autosaved atomically to `scratchpad.txt` in the config folder one second
    after the last edit, when the window closes and at exit. CRLF is read as LF. `--ini none`: in memory only.
    Ctrl+Shift+S (also from the terminal) opens it, focuses it when it is behind other windows, or closes it when
    it has the focus; not while the browser has the keyboard.
76. Worktree cleanup asks first (user's request, 2026-12-07; §7; `project/worktrees_clean.cpp`,
    `project/worktrees_files.cpp`, `app/worktree_clean_ui.cpp`): decision 69's one-click removal becomes a modal.
    `worktree_clean_scan` only lists the candidates (same rules; kept counts shown as "Not listed: …"); the worker then
    measures each folder (`worktree_dir_size`, never following reparse points) while the window shows them grouped by
    project, all checked, with tri-state project / select-all checkboxes (`ui_checkbox` `mixed`) and sizes. Clean up
    deletes the checked ones in order: `worktree_clean_remove` re-reads `git worktree list` and re-runs every rule (the
    state may have changed since the scan), deletes the files itself (`worktree_delete_contents`: all but the top
    `.git` file, read-only cleared, links removed not followed) so the bar can follow bytes, then
    `git worktree remove --force` (missing files make it "dirty"; still refused when locked) and `git branch -d`. The
    window shows "Deleting <project>/<worktree> (size)  n / total  (bytes / total bytes)"; Stop ends after the current
    one; the toast reports removed / freed / failed / changed since the scan.
77. Command palette (user's request, 2026-12-07; §12; `app/palette.*`, `app/palette_items.cpp`,
    `text/palette_match.*`): Ctrl+Shift+P / View → Command palette… searches everything the app can do or show and
    runs or jumps to the pick. Menu items became `COMMAND` rows the menus draw (`MENU_COMMAND`), so a new menu item
    is in the palette without another list to edit; state-dependent rows (panels, themes, settings, chats, projects,
    accounts) come from `PALETTE_SOURCE` functions run on open. Settings rows are small per-page tables beside the
    page code rather than harvested from the drawing (ImGui can't enumerate widgets that aren't drawn); a row's
    `row` label must match the label the page draws, which is what the jump flash finds.
78. Search all chats index (user's request, 2026-12-08; §13, decision 71; `project/session_index.*`,
    `project/session_search.*`, `app/chat_search_ui.cpp`): every keystroke used to re-read and JSON-parse every
    session file (~500 ms for 270 chats / 156 MB, 115 MB of it tool output nobody searches). Now a session is turned
    once into a `SessionSearchDoc`: the exact strings the chat view draws that search looks at (markdown leaf blocks,
    tool names and argument summaries, run titles, attachment / notice labels) with their `ChatMatch` locations, so a
    query is a plain scan of ~8 MB (2-10 ms) with results identical to the old walk. The search worker owns a
    `SessionIndex` for the app's lifetime: opening the dialog re-lists the session folders (and again at most every
    1.5 s while typing) and rebuilds only files whose time or size changed, biggest first on `job_for` workers (cold
    build ~60 ms); title / flag changes come from the listed header (archive keeps the file time). Parsing replaces
    tool-result and thinking `text` (plus `data` / `opaque` blobs) with stand-ins before `json_parse`. Open sessions
    are re-snapshotted only when `session_open_key` (counts, pool size, part flags, live blocks, `tr_gen`) changed;
    the worker publishes which keys its index holds.
79. The side panel can be hidden again (user's request, 2026-12-08; `app/shell.cpp`): a dock-right icon button left of
    the caption buttons, View > Side panel and Ctrl+Alt+B toggle it (`SidePanel=` in `layout.ini`, a new key so old
    `ShowRight` lines stay ignored). Revealing a tab (Ctrl+J, View items, `panel_focus`) shows it. The sidebar stays
    always shown.
80. Marquees run on a display-refresh clock (`app/ui_marquee.cpp`, timing in `text/marquee.h`): the offset is a
    function of DWM's refresh counter, stepping whole pixels at an even cadence (k px a frame or 1 px every n frames),
    and gliding asks for a frame every refresh. Wall-clock offsets rounded to pixels, drawn on wake-up timers that
    land on every first or second vsync, juddered (tasks rows, composer selector strip).
81. Credential Manager calls are serialized across processes (flaky test hunt, 2026-12-08; `acct/acct_secret.cpp`,
    `tests/test_main.cpp`): writes and deletes made at the same time from different processes get lost: `CredWriteW`
    succeeds and reads back, and the credential is gone seconds later (from 4 parallel test runs on). Parallel
    `ade-tests` runs in agent worktrees made the account / ChatGPT / loop tests flaky, and the lost deletes piled up
    test credentials until the per-user store was full (`CredWriteW` → `ERROR_NOT_ENOUGH_MEMORY`, for every app). All
    our calls hold one per-user mutex (a timeout goes ahead unlocked); test runs purge their own prefix at exit and
    dead runs' at start (`acct_secret_purge`). Other programs writing the store at the same time are not covered.
