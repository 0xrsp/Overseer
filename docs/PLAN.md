# multi-acc-ade — plan

Design and decisions: [DESIGN.md](DESIGN.md). Remove items here when they land.

## Open questions

- **Q1 Names**: exe `ade.exe`, display name "multi-acc-ade"? (data folder / credential prefix use `multi-acc-ade`.)
- **Q2 Script runtime** to bundle for throwaway scripts (DESIGN §11). Recommendation: **embeddable CPython**
  (~12 MB zip, PSF license, stdlib only) — models write Python most reliably and the stdlib covers what scratch
  scripts need (json, re, pathlib, csv, sqlite3, urllib, subprocess, zipfile). Alternative: **Bun** (~100–160 MB,
  fastest start, Node-compatible JS / TS, and `bunx` replaces Node for npm MCP servers). Rejected: Lua (tiny but no
  JSON / regex / dir walk / HTTP in its stdlib, models less fluent → more retries), QuickJS (1.6 MB but not
  Node-API compatible: models write `require('fs')`). One-liners stay in bash / sed / awk / perl from Git Bash.
  To measure before deciding: cold start of embeddable Python vs Bun on this machine (installed Python 3.15 measured
  ~185 ms here, which is suspicious — Defender / site-packages; perl 15 ms, bash 34 ms).
- **Q3 Antigravity accounts**: does `agy` honor a per-instance config / home directory (like `CLAUDE_CONFIG_DIR`,
  `CODEX_HOME`)? Needs a test; else fall back to separate Windows user profiles or one Antigravity account only.
- **Q4 Gemini adapter**: `generateContent` streaming or the newer Interactions API (spike in M3).
- **Q5 Sign in with ChatGPT**: read OpenAI's OSS developer docs, register the client as required, confirm the
  allowed endpoints / base URL for plan usage.
- **Q6** Which instruction files to honor by default (`AGENTS.md` only, or also `CLAUDE.md` / `GEMINI.md`).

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
- `skill-creator`: lets the agent write new skills for the user.

## Curated MCP servers (offered, opt-in, not bundled)

GitHub (remote), docs lookup (Context7-style), Postgres / SQLite, Sentry, Linear / Jira, `peregrine-cli mcp`.

## Risks

- Provider terms changed several times in 2026; subscription access stays only on vendor-sanctioned paths, and the ACP
  layer stays thin so a change is a config change.
- ACP v2 is in preview: target v1, negotiate v2 later.
- CEF size and security-update cadence.
- Gemini thought-signature rules are the most error-prone adapter work.
- Markdown renderer + syntax highlighter + diff UI are a real chunk of GUI work.
