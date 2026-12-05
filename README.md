<p align="center"><img src="assets/overseer-logo-256.png" width="96" alt="Overseer logo"></p>

<h1 align="center">Overseer</h1>

<p align="center">A lightweight native Windows workspace for coding agents, with many accounts per provider.</p>

Overseer lets you chat with coding agents that read, edit and run things in your project. It has its own agent loop
over the Anthropic, OpenAI and Gemini APIs, and it can also run Claude Code, Codex and Antigravity unmodified over ACP
(Agent Client Protocol), each signed in with its own login. The account manager holds any number of accounts and API
keys per provider. Each session picks its own account, model and effort, so you never sign in or out for the whole
app.

![A chat with a todo list, a markdown reply, and the Changes panel showing the agent's diff](docs/img/overseer.png)

## Features

- **Two kinds of backend**: the native loop over API keys (Anthropic, OpenAI, Gemini / Vertex AI,
  OpenAI-compatible endpoints, Sign in with ChatGPT), and the official harnesses over ACP. Overseer never reads the
  harnesses' tokens.
- **Accounts**: many accounts and keys per provider, with token / cost usage and plan limits. Keys are kept only in
  Windows Credential Manager.
- **Projects and chats**: project folders with their own sessions, defaults and permission rules, plus project-less
  chats in scratch folders. Sessions can be rewound to checkpoints.
- **Agent tools**: read / write / edit with diffs, glob, grep, a Git Bash shell, todos, permission modes,
  compaction, subagents, background tasks, MCP servers and Agent Skills. `AGENTS.md`, `CLAUDE.md` and `GEMINI.md`
  are picked up.
- **Embedded browser** (Chromium / CEF), with a browser MCP so agents can check the pages and web apps they build.
- **Terminal and Changes panels**, and bundled ripgrep, fd, jq, Python and
  [Peregrine](https://github.com/0xrsp/peregrine-decomp) on the agent's PATH.

## Requirements

Windows 10 or 11, x64. The release zip bundles everything else it needs (CEF, ripgrep, fd, jq, Python, Peregrine).
Help → Setup and Help → Tools show what is installed and offer `winget` installs.

| Dependency | Required? | Used for |
|---|---|---|
| [Git for Windows](https://git-scm.com/download/win) | Required | git, and Git Bash as the agent's shell (Claude Code needs it too) |
| An API key (Anthropic, OpenAI, Google) or a ChatGPT / Claude / Google AI plan | Required (at least one) | Running an agent |
| [Claude Code](https://docs.anthropic.com/en/docs/claude-code/setup) | Optional | Claude plan accounts (through `claude-agent-acp`) |
| [Codex CLI](https://github.com/openai/codex) | Optional | ChatGPT plan accounts through Codex |
| [Antigravity](https://antigravity.google/) (`agy`) | Optional | Google AI plan accounts |
| [Node.js](https://nodejs.org) | Optional | npm-packaged MCP servers (`npx ...`), and the Claude Code / Codex ACP adapters when they aren't installed on their own |
| [uv](https://docs.astral.sh/uv/) | Optional | Python-packaged MCP servers (`uvx ...`) and scripts that need pip packages |

## Install

Download `Overseer-<version>-win-x64.zip` from [Releases](https://github.com/0xrsp/Overseer/releases), extract it
anywhere and run `Overseer.exe`. There is no installer. The exe is not code-signed yet, so SmartScreen may warn on
first launch ("More info" → "Run anyway").

Sessions and app data go to `%LOCALAPPDATA%\multi-acc-ade`, and settings to `%APPDATA%\multi-acc-ade`. If a
`multi-acc-ade.ini` file sits next to the exe, Overseer uses that one instead (portable mode).

## Build

You need [simpbuild](https://github.com/0xrsp/simpbuildcpp/releases) (`simpbuild` on `PATH`),
[LLVM](https://github.com/llvm/llvm-project/releases) (`clang-cl`, `lld-link`, `llvm-rc` on `PATH`), Visual Studio or
its Build Tools (only for the MSVC headers and libraries) and the Windows SDK. No developer prompt (`vcvars`) is
needed. `simpbuild` downloads CEF and the bundled tools (pinned and SHA-256 checked).

```
git submodule update --init      # third_party/libzcomms + third_party/sane-win-term + third_party/libextupdate (or clone with --recursive)
simpbuild build -c release
build\sb-release\ade-tests.exe
build\sb-release\Overseer.exe
```

- `simpbuild build` builds the debug configuration into `build\sb-debug\`.
- `simpbuild build -c release package` builds the portable zip and `SHA256SUMS.txt` in `dist/`.
- `ADE_BUNDLE_TOOLS=0` skips downloading rg / fd / jq / Python / Peregrine.
- The tests never call real provider APIs or touch your accounts. For scripted runs, use
  `Overseer.exe --ini none --data-dir <scratch> --fake-provider <recording-dir>`, which replays recorded streams.

Architecture and the decision log: [docs/DESIGN.md](docs/DESIGN.md). Remaining work: [docs/PLAN.md](docs/PLAN.md).

## Provider terms

Overseer only uses subscriptions in ways the providers allow. Claude and Antigravity plans are used only through
their official, unmodified harnesses. ChatGPT plans go through OpenAI's supported sign-in. API keys are used directly.
Overseer never copies or reuses a harness's OAuth tokens, and it never rotates between subscription accounts to get
around rate limits. Details are in
[DESIGN.md §1](docs/DESIGN.md#1-provider-rules-read-2026-12-04--why-there-are-two-kinds-of-backend).

## License

MIT, see [LICENSE](LICENSE). Third-party components (Dear ImGui, Inter, CEF / Chromium, ripgrep, fd, jq, CPython)
are listed with their licenses in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
