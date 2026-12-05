# multi-acc-ade — plan

Design and decisions: [DESIGN.md](DESIGN.md). Remove items here when they land.

## Open questions

- **Q3 Antigravity accounts on Windows** (DESIGN §1). Measured 2026-12-04: `agy` keeps its login in Credential
  Manager as one global entry (`gemini:antigravity`, present on this machine), and per third-party reports (agy 1.2.x)
  `--gemini_dir` / `ANTIGRAVITY_GEMINI_DIR` only move conversations, not the login. Token-swapping tools exist but
  copy agy's credentials, which the Antigravity terms forbid (§6 (a)), so we won't. Left to test (needs agy installed
  + a second Google account signed in by the user): whether any supported option gives a per-directory login on
  Windows. Fallback: one Antigravity account per Windows user, shown as such in the account manager.

## Security follow-ups (from the 2026-12-04 review, DESIGN decision 43; need a decision)

- **Project trust**: a repo's own `.git/config` can still run commands through `filter.<x>.clean` during the
  prompt's `git status` (fsmonitor is already off). Fix needs a trust step per project (like VS Code's workspace
  trust) or skipping the git summary for untrusted folders.
- **Browser as an outbound channel**: in ask mode `browser_navigate` / `type` / `click` run unasked (default
  `allow mcp__ade__browser_*`), so a prompt-injected agent can send what it read to any site, while `web_fetch`
  asks. Option: ask for navigations to a new origin outside full mode.
- **MCP server env values** (`Env=NAME=VALUE`, often tokens) are stored in plain text in the ini; move values to
  Credential Manager like account keys.
- **Caller token on the bridge's command line** (`--mcp-caller`): readable by any same-user process, which could
  reuse a full-mode chat's authority over the pipe. Option: pass it through the ACP `env` instead.
- Smaller: TLS revocation checking is off (`WINHTTP_ENABLE_SSL_REVOCATION`; breaks offline / some proxies); stb's
  undo buffer of a password field keeps a typed key until reused; snapshot `- text:` lines are unquoted, so page
  text can show a fake `[ref=eN]` (refs are re-validated, so it can only point at a real element).

## Resolved

- Browser sandbox (2026-12-04): the user chose the CEF bootstrap restructure — `ade.exe` = CEF's bootstrap loading
  the app from `ade.dll`, sandbox on, one exe for all subprocesses — done, sandbox verified (DESIGN §8, decision 17). Cost:
  the app needs the CEF files next to it. Release still needs: code signing of ade.exe + chrome_elf.dll + ade.dll
  with one certificate, our icon on ade.exe, a version number, an installer granting the network-sandbox folder ACL.
- Q4 Gemini: `streamGenerateContent` (DESIGN decision 13).
- Q5 Sign in with ChatGPT: OpenAI's open-source token sharing with dynamic client registration — nothing for the
  user to register (DESIGN §1, decision 16). Not yet tried against the real service.
- Q7 Python cold start: a launch delay specific to files named `python.exe` on this machine (0.1–1 s); the
  bundled `python3.exe` / `python` copies start in ~50 ms (DESIGN §11, decision 15).
- Q1 names: exe `ade.exe`; repo / data folder / credential prefix `multi-acc-ade`.
- Q2 script runtime: embeddable CPython, stdlib only (DESIGN §11).
- Q6 instruction files: all of `AGENTS.md`, `CLAUDE.md`, `GEMINI.md` (DESIGN §7).
- Claude Code per-account isolation (measured 2026-12-04, Claude Code 2.1.322): `CLAUDE_CONFIG_DIR=<dir>` → that
  dir's own login (`claude auth status` logged out in a fresh dir while the default is logged in). Note:
  `claude-agent-acp` needs Claude Code ≥ 2.1.328 to pass MCP servers / settings.

## Build waves (parallel agents, one worktree + branch each, merged into `dev`)

Shared contracts are written by the orchestrator before a wave starts; agents own disjoint files.

- **Wave 0 (done)**: M0 skeleton + contracts: `net/sse`, `llm/{ids,transcript,stream,provider,models}`,
  `app/panel.h` (self-registering panels / hooks), dev flags.
- **Wave 1** (6 agents): `net` HTTP + OAuth · `llm` Anthropic + OpenAI-compatible adapters · `llm` OpenAI
  Responses + Gemini adapters · `agent` tools + permissions + checkpoints · `config` ini + `acct` accounts /
  Credential Manager + `project` session store · `text` markdown / highlight / diff + Chat panel rendering.
- **Wave 2**: agent loop (worker, request → stream → tools → loop) · GUI wiring (accounts manager, composer
  selectors, sessions, permission prompts, Changes panel) · CEF browser panel · MCP client / server · ACP client ·
  terminal panel (term / pty from sane-win-term) + prompt assembly + skills.
- **Wave 3**: browser MCP over CDP · harness backends · Sign in with ChatGPT · compaction + subagents · bundling
  (rg / fd / jq / python) · polish (notifications, palette, slash commands).

### Notes for wave 2 (from wave 1 reports)

- Agent loop: repair transcripts before a request (tool call without a result → synthetic error result; never
  end on an assistant message); keep `system` + tool list stable within a session (Claude 5.5 / Fable reject
  old thinking blocks after a change: 400 "bound to a different conversation").
- `ModelInfo` could carry the capabilities model-list endpoints report (effort levels, thinking modes, web
  search, PDF) so unknown models get correct settings.
- Compat adapter passes effort straight through as `reasoning_effort`; some servers reject `xhigh` etc. — let
  the user set per-endpoint accepted levels.
- Contracts to add: `REQ_PRO_MODE` (OpenAI `reasoning.mode: "pro"` for `MF_PRO_MODE` models); a request path
  prefix / adapter variant for the ChatGPT backend (done: `llm/openai_chatgpt`); optional `phase` field on parts; Gemini
  continuation token for > 64K output; a shared "write parsed JSON value" helper in `zc/json.h` (libzcomms; adapters keep
  private copies now).
- Diff view: horizontal scroll for long lines. Toast notifications. `--prompt` flag.
  Account chip label is cut ("Personal · Anthro") in the composer.
- ChatGPT: loop retry on 401 via `account_auth_unauthorized` (loop-ext); `OAuthCallback` / `OAuthTokens` lack
  `client_id` / `scope` (chatgpt has its own listener); drop `ChatGptTokens` from `accounts.h`; "Using ChatGPT
  plan" label + Manage usage link near the model selector (OpenAI UI guidelines); ID token not re-verified
  after refresh. No real sign-in tested yet.
- Terminal (sane-win-term's library, decision 49): check the 32 px tab strip and the floating settings window in
  the side panel (maybe smaller / a "Terminal" page in our settings: its `docs/EMBEDDING.md`); push the submodule's
  library commits to sane-win-term's `dev` (the submodule points at them). `env_info.h` / `proc.h` comments outdated (programs line format, `;`-list path_prepend);
  `state.cpp` duplicates `tool_bundled_bin_dir()`.
- Fonts: emoji sequences (ZWJ families, skin tones, flags) render as their components and complex scripts
  (Arabic / Hebrew RTL + joining, Indic / Thai marks) are unshaped: needs a run-level shaping hook in text drawing
  (DirectWrite `IDWriteTextAnalyzer` per run → glyph ids in the atlas). Text-default emoji are colored by a fixed list
  (U+FE0F after a code point isn't seen); color glyphs that use the foreground color are drawn white.
- Chats: env block says "Project folder" for a chat's scratch folder; File menu item order across hooks isn't fixed (New chat may follow
  Settings); Ctrl+N and the delete dialog untested in a GUI run.
- Usage: no per-message cost for harness replies (no Msg cost field); plan usage not persisted across restarts;
  a reopened Claude Code session may count earlier cost again on the first update; no end-to-end test of
  apply-on-pick (fake ACP agent has no effort option); `ui_widgets_pickers.cpp` checks effort against the table.
- Browser MCP: the browser tools ignore the caller identity, so all sessions share one "current tab" and
  new tabs use the active session's project (should use the caller's); iframes not in snapshots; no native HTML5 drag & drop; "user
  navigated your tab" notice untested; `--mcp-bridge` path untested end to end with a real harness.
- Harness: plan →
  todos on reopen; agent slash commands / titles ignored; token usage (only cost); effort mask per account, not per
  model; deny message not forwarded (no ACP field); exact checkpoints need a pre-write hook in `acp_fs.cpp`.
- Subagents (DESIGN §12, decision 55): subagents don't auto-compact; the `task` tool row has no link to its
  subagent view (the bar / sidebar / Tasks tab have); harness agents' own subagents (Claude Code's Agent tool) aren't
  listed; finished ones and the agent-started-chat links are lost at exit; a rewind keeps the finished ones listed;
  the view starts with the subagent preamble in full.
- `HttpResult.final_url` (after redirects) for web_fetch; skill folders as extra read-only roots for `read`;
  html2md: unclosed emphasis across blocks in malformed HTML can leave a stray `*`. Rate-limit headers not yet
  captured by the loop. Occasional empty first `--shot` frame (timing in main_gui).
- Session delete must also delete its checkpoints folder; MCP server `env` secrets should live in Credential
  Manager, not the ini.
- ade app tools (DESIGN §9): agent-started chats aren't marked in the tab strip / session list (only "(yours)" in
  chat_list) and the record is lost on restart (depth limit restarts at 0); `chat_wait` from a harness is bounded by
  the harness's own MCP call timeout (Codex ~60 s: default timeout_s is 50); `--mcp-caller` untested with real
  harnesses; closing a tab whose worker sits in an ade call blocks the UI up to 5 s (the call's UI timeout).
  Decision 56 tools: harness `ask_user` only tested with a faked harness turn (`test_ask_ext`), not a real Claude
  Code / Codex. `chat_changes` / `chat_rewind` / `chat_tasks` need the chat open (opened as a background tab where
  that's harmless). A rewound harness chat keeps the agent's own memory. No total size cap on a message's
  attachments (as in the composer). The notify toast is ≤ 200 B (`Toast.text` is 256). Deleting a session leaves
  the harness's saved session-id file behind.
- `fs_real_path` / `fs_confine` open the path, so a symlink inside a caller's folders pointing at `\\host\share`
  sends NTLM during the containment check itself (attachments, `open_file`, reverts, rewinds, `read`): refuse a
  reparse target that is UNC before opening it (walk with `FILE_FLAG_OPEN_REPARSE_POINT`). Needs symlink rights.
- Peregrine (DESIGN §9, decision 35): not yet tried with a real model or harness (only the fake server and the real
  CLI through the gateway in tests); harnesses don't see the bundled `peregrine` skill (only the server's
  instructions and `help`); Codex's ~60 s MCP timeout cuts long `emu_run` / big decompiles; no "Open in Peregrine"
  (bundle `peregrine.exe` too and use `peregrine-cli mcp --attach` so the user watches the agent's edits live);
  no UI showing the running children; `--data-dir` keeps Peregrine's databases apart but normal runs share them with
  the user's Peregrine GUI (agent edits show there, tagged `source=agent`). Bumping Peregrine: change the version,
  the exe SHA-256 (its `SHA256SUMS.txt`) and the license hashes in `cmake/bundle.cmake`, then check that the gateway
  classes still match (`help` index; `ade-tests peregrine` with the bundled CLI).
- UI redesign follow-ups (DESIGN §12, decision 19): no minimum window size (`WM_GETMINMAXINFO`); the window
  repaints only after a live resize ends; dialog close buttons and the terminal / browser tab strips are still
  ImGui's (restyled); the slider grab and radio buttons are stock shapes; the web page doesn't follow the app
  theme; a command palette would fit the title bar.
- Attachments (DESIGN §12): no drop-hover highlight (WM_DROPFILES has no drag enter / leave: needs an OLE
  `IDropTarget`); images dragged from a browser (no file) aren't accepted; files load on the UI thread (a 10 MB PDF
  is a short hitch); no "paste as plain text" shortcut (the chip menu has "Insert as text"); attachments aren't
  restored into the composer by rewind. Image previews ignore EXIF orientation (phone photos may show rotated) and
  show an animated GIF's first frame; PDFs have no preview.
- Background tasks (DESIGN §6, decision 33): harness agents' own background tasks (Claude Code / Codex) aren't
  listed (ACP doesn't report them); subagents' background shells have no UI and end with the subagent; tasks
  don't survive an app restart or a closed session; the tool row of the `shell` call that started a task doesn't
  link to its window; the output window shows the cleaned text (no ANSI colors).
- Pull request CI (DESIGN §6, decision 52): not yet tried against real GitHub (fake gh only); watches aren't kept
  across restarts or a closed session (a busy tab's session keeps them until it closes); PRs a subagent opens aren't
  watched; no way to watch a PR the agent didn't open (a `/watch <url>` command would fit); no toast / taskbar flash
  when CI finishes while the window is unfocused (the agent's turn end notifies); GitHub Enterprise hosts and other forges not handled
  (enterprise hosts would need a check that gh is signed in to that host before pointing it there).
- Titles (DESIGN §6): Codex / Antigravity sessions get no AI title (the first line stays; `codex exec` would do);
  the `claude -p` title run isn't booked in usage and has no end-to-end test (manual probe only); no re-title after
  a rewind to the start.
- Composer drafts (DESIGN §12): in memory only (lost at exit, where blank sessions with a draft are deleted too);
  ImGui's undo history of the input isn't kept per session.
- Anthropic: `anthropic-version: 2026-10-21`; server-tool blocks stored as `PF_SERVER_TOOL` parts (raw block
  JSON in `opaque`, replayed verbatim by Anthropic only).

## Milestones

- **M0 Skeleton**: repo layout, CMake presets (debug / release), clang-cl flags as peregrine, `core/` + `config/` +
  `term/` + `pty/` + `shell/` copied in, ImGui docking window + theme (from peregrine / ez-pc-bench), ini, test
  runner, dev flags, `.rc` manifest (asInvoker, PerMonitorV2, longPathAware).
- **M1 Talk to one model**: WinHTTP + SSE parser, Anthropic adapter, accounts (API keys in Credential Manager),
  model list + effort dropdown, streaming markdown transcript, session JSONL.
- **M2 Agent**: tool table (read / write / edit / glob / grep / shell / todo / ask_user), permission modes + rules,
  Changes panel with diffs, checkpoints + rewind, projects, global + project instructions, prompt assembly +
  preamble, bundled rg / fd / jq.
- **M3 All providers**: OpenAI Responses + Gemini adapters, capability table refresh, provider switching, usage /
  cost / rate-limit display, OpenAI-compatible endpoints.
- **M4 Browser**: `cmake/cef.cmake`, `ade-cef.exe`, OSR shared-texture panel, input, per-project profiles, CDP
  bridge, browser MCP tools, agent / user handover.
- **M5 MCP + skills**: MCP client (stdio, HTTP), config import, skills discovery + `skill` tool, bundled skills
  (below), `ade` MCP server, `--mcp-bridge`.
- **M6 Harnesses**: ACP client; Claude Code / Codex / Antigravity backends with per-account config dirs, login in a
  terminal tab, our MCP servers + appended instructions passed in, ACP permission requests in our UI, model / effort
  from ACP config options.
- **M7 Polish**: Sign in with ChatGPT, compaction, subagents, terminal panel, notifications, command palette, slash
  commands, image input, `web_fetch`, background shells.
- **M8 Distribution**: portable zip / installer, first-run wizard (find git / harnesses, add the first account),
  on-demand downloads (script runtime, uv, Node, harnesses) with pinned hashes.

## Bundled skills (M5)

- `ade-browser-testing`: verify a web UI with the browser tools (dev server as a background shell, snapshot → act →
  console → screenshot).
- `windows-from-bash`: Git Bash on Windows — path forms, quoting, `cmd //c`, UTF-8 pitfalls, long paths, killing
  process trees, calling PowerShell when needed.
- `git-workflow`: branch / commit hygiene that defers to project rules (e.g. no co-author trailers).
- `skill-authoring`: lets the agent write new skills for the user.
- `peregrine`: reverse engineering with the bundled Peregrine through the `peregrine` server's tools.

## Curated MCP servers (offered, opt-in, not bundled)

GitHub (remote), docs lookup (Context7-style), Postgres / SQLite, Sentry, Linear / Jira. (Peregrine is bundled:
DESIGN §9.)

## Risks

- Provider terms changed several times in 2026; subscription access stays only on vendor-sanctioned paths, and the ACP
  layer stays thin so a change is a config change.
- ACP v2 is in preview: target v1, negotiate v2 later.
- CEF size and security-update cadence.
- Gemini thought-signature rules are the most error-prone adapter work.
- Markdown renderer + syntax highlighter + diff UI are a real chunk of GUI work.
