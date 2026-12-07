# multi-acc-ade

Lightweight native Windows agentic dev environment: chat with coding agents (own agent loop over the Anthropic /
OpenAI / Gemini APIs, plus Claude Code / Codex / Antigravity driven over ACP), an account manager holding many
accounts / API keys per provider, projects, saved instructions, an embedded CEF browser with a browser MCP. C++ /
simpbuild / clang-cl, Dear ImGui (Win32 + D3D11). Architecture and decisions live in [docs/DESIGN.md](docs/DESIGN.md) —
read it first and keep it updated (decision log §15). What is left to do is in [docs/PLAN.md](docs/PLAN.md): add
items there and remove them when they land. Conventions follow `K:\source\peregrine-decomp` and
`K:\source\sane-win-term`.

## Git

- All work happens and stays on `dev` (agents: their own branch / worktree, merged into `dev`). Never commit to
  `main` unless the user asks.
- Do NOT add yourself as co-author: no `Co-Authored-By` trailer, no "Generated with Claude" lines.
- Commit messages: short one-line subject. Omit the body unless genuinely needed; then keep it to a few lines.

## Code style

- C-style C++: procedural, data-oriented. Plain structs + free functions, flat arrays indexed by `u32` ids, static
  tables instead of class hierarchies (provider adapters, tools, commands, hotkeys are table rows).
- Light C++ only: `std::atomic`, `constexpr`, `enum class` / plain enums, default member initializers, occasional
  small templates / lambdas where they clearly simplify. Fixed-width types from `zc/types.h`.
- Avoid: inheritance / virtuals, exceptions (`/EHs-c-`), RTTI, iostreams, smart pointers, STL containers, hidden
  allocations. Use `Vec<T>`, arenas, fixed arrays, `VirtualAlloc` with explicit ownership. CEF only through its C API.
- Strings: UTF-8 `char` inside the program, UTF-16 only at Win32 calls. Fixed-size buffers are always bounds-checked.
- Everything from outside is untrusted: provider responses, SSE streams, ACP / MCP messages, child process output,
  web pages. Bounded sizes, malformed input degrades, never crashes or hangs.
- Secrets (API keys, tokens) live only in Windows Credential Manager: never in the ini, logs, transcripts, crash
  reports or test output. Harness credentials are never read by us at all.
- `src/llm` adapters, `src/net` SSE parsing and config parsing stay pure (no `<windows.h>`): tested with
  byte strings / recorded streams.
- No central lists to edit: simpbuild picks up sources by glob; tests
  self-register with `TEST(fn, "label")`.
- ODR: types local to one `.cpp` go in an anonymous namespace; header types are unique project-wide.
- Use Win32 APIs directly. No dependencies beyond Dear ImGui, Inter, CEF (binary distribution, fetched by `tools/cef_setup.ps1`),
  libzcomms (`third_party/libzcomms` submodule: shared code of the sibling apps), sane-win-term
  (`third_party/sane-win-term` submodule: the terminal panel), libcodeedit (`third_party/libcodeedit` submodule: the
  code editor, syntax highlighting and file types; its own tests live there, not in `tests/`), libextupdate
  (`third_party/libextupdate` submodule: self-update) and the Windows SDK without discussing first. Vendored code in `third_party/` is never edited by hand.
- Code should be clean and readable: short files per area, clear names, comments only where intent isn't obvious.

## Build

- simpbuild + clang-cl + lld, no vcvars: `simpbuild build -c release` (or `simpbuild build` for debug). Keep both
  configurations warning-free.
- Tests: `build/sb-release/ade-tests.exe [filter] [-v]`. Must pass before committing finished work. Tests never call
  real provider APIs or spend tokens (recorded streams / fake agents), never touch the user's accounts (test
  credential prefix), start only non-elevated processes.
- GUI: `build/sb-release/Overseer.exe` (the product is named Overseer; code, targets and data folders keep `ade` /
  `multi-acc-ade`). Always pass `--ini none` (or a scratch file) and `--data-dir <scratch>` in scripted
  runs so the user's settings, sessions and accounts are never touched; use `--fake-provider` instead of real keys.
- Screenshots of the GUI for checking: capture only the app window (`--shot`, PrintWindow), never the whole screen.
  Never close an ade window the user has open — build with the other configuration if the exe is locked.
- Don't rewrite source files through PowerShell `Get-Content` / `Set-Content` (garbles UTF-8). Use the Edit tool or
  `[IO.File]::ReadAllText/WriteAllText`.
