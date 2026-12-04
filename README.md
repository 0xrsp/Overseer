<p align="center"><img src="assets/overseer-logo-256.png" width="96" alt="Overseer logo"></p>

<h1 align="center">Overseer</h1>

<p align="center">A lightweight native Windows environment for coding agents, with many accounts per provider.</p>

Chat with a coding agent that reads, edits and runs things in your project. You can use Overseer's own agent loop
over the Anthropic, OpenAI and Gemini APIs, or run Claude Code, Codex and Antigravity unmodified over ACP (Agent
Client Protocol), each signed in with its own login. The account manager holds any number of accounts and API keys
per provider. Each session picks its own account, model and effort, so you never log in or out for the whole app.

Written in C++ with Dear ImGui (Win32 + D3D11). The main exe is small, the UI stays responsive while the agent works,
and the app uses no CPU when idle.

## Features

- **Two kinds of backend**
  - Native agent loop over the provider HTTP APIs: API keys for Anthropic, OpenAI and Google (Gemini API or a Vertex
    AI base URL), OpenAI-compatible endpoints, and Sign in with ChatGPT.
  - Harnesses over ACP: Claude Code (`claude-agent-acp`), Codex (`codex-acp`) and Antigravity (`agy acp`). They run
    unmodified with their own credentials, and Overseer never reads their tokens. Installed CLIs are found
    automatically and use your existing terminal login.
- **Accounts**: many accounts and keys per provider, with token / cost usage and plan usage (5-hour and weekly limits
  for Claude plans). Each provider's real reasoning-effort levels are offered per model.
- **Projects and chats**: project folders with their sessions, defaults and permission rules, plus project-less chats
  that each get a scratch folder. Sessions are saved as JSONL, with checkpoints and rewind.
- **Agent essentials**: read / write / edit with diffs, glob, grep, a Git Bash shell over ConPTY, todo lists,
  permission modes, compaction, subagents, background tasks, queued prompts, MCP servers and Agent Skills.
- **Saved instructions**, global and per project. `AGENTS.md`, `CLAUDE.md` and `GEMINI.md` are picked up.
- **Embedded browser**: sandboxed Chromium (CEF) inside the UI. Agents get a browser MCP (`navigate`, `snapshot`,
  `click`, `type`, `screenshot`, `console`, `network`, ...) to check the pages and web apps they build.
- **Terminal and Changes panels**: a built-in terminal plus a diff view of what the agent changed.
- **Bundled tools**: ripgrep, fd, jq and an embeddable Python (stdlib only) are on the agent's PATH.

## Install

Download the latest `Overseer-<version>-win-x64.zip` from
[Releases](https://github.com/0xrsp/Overseer/releases), extract it anywhere and run `Overseer.exe`. There is no
installer. Requires Windows 10 or 11 (x64). [Git for Windows](https://gitforwindows.org/) is needed for the agent
shell; Help → Setup offers to install it.

- Sessions and app data go to `%LOCALAPPDATA%\multi-acc-ade`, settings to `%APPDATA%\multi-acc-ade` (or
  `multi-acc-ade.ini` next to the exe for a portable setup).
- API keys and tokens are stored only in Windows Credential Manager, never in config files, logs or transcripts.
- The executables are not code-signed yet, so SmartScreen may warn on first launch ("More info" → "Run anyway").

## Build from source

Requirements: CMake ≥ 3.29, Ninja, and LLVM (clang-cl, lld, llvm-rc) on PATH, plus the Windows SDK. No Visual Studio
developer prompt is needed. The CEF binary distribution and the bundled tools are downloaded by CMake (pinned and
SHA-256 checked).

```sh
cmake --preset release
cmake --build --preset release -- -j 6
build/release/Overseer.exe
```

- Use `debug` in place of `release` for a debug build.
- Tests: `build/release/ade-tests.exe [filter] [-v]`. They never call real provider APIs and never touch your accounts.
- Portable zip: `cmake --build --preset release --target package` (writes to `dist/`).
- `-DBUNDLE_TOOLS=OFF` skips downloading rg / fd / jq / Python.

Scripted or test runs should keep away from your real settings and accounts:

```sh
Overseer.exe --ini none --data-dir <scratch> --fake-provider <recording-dir>
```

`--fake-provider` replays recorded streams, so no tokens are spent.

## Repository layout

| Path | Contents |
|---|---|
| `src/core`, `src/config` | types, containers, JSON, ini, logging, jobs |
| `src/net` | WinHTTP client, SSE parser, OAuth PKCE |
| `src/llm` | neutral transcript, provider adapters, model capability table |
| `src/agent` | agent loop, tools, permissions, compaction, checkpoints |
| `src/acp`, `src/mcp` | ACP client (harnesses), MCP client and server |
| `src/acct`, `src/project` | accounts and Credential Manager, projects and session store |
| `src/browser` | CEF helpers, accessibility snapshots for the browser MCP |
| `src/term`, `src/pty`, `src/shell` | VT emulator, ConPTY, shell detection |
| `src/text` | markdown, syntax highlighting, diff |
| `src/app` | the GUI |
| `skills/` | Agent Skills shipped with the app |
| `tests/` | `ade-tests` and recorded streams / fake agents |

Architecture and the decision log are in [docs/DESIGN.md](docs/DESIGN.md). Remaining work is listed in
[docs/PLAN.md](docs/PLAN.md). Code style and contribution rules are in [CLAUDE.md](CLAUDE.md).

## Provider terms

Overseer only uses subscriptions in ways the providers allow. Claude and Antigravity plans are used only through
their official, unmodified harnesses. ChatGPT plans go through OpenAI's supported open-source sign-in. API keys are
used directly. Overseer never copies or reuses a harness's OAuth tokens, and it never rotates between subscription
accounts to get around rate limits. Details are in [DESIGN.md §1](docs/DESIGN.md#1-provider-rules-read-2026-12-04--why-there-are-two-kinds-of-backend).

## License

MIT, see [LICENSE](LICENSE). Third-party components (Dear ImGui, Inter, CEF / Chromium, ripgrep, fd, jq, CPython) are
listed with their licenses in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
