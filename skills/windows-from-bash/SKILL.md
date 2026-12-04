---
name: windows-from-bash
description: Practical rules for running commands on Windows from Git Bash - path forms (C:/x vs /c/x), quoting for Windows programs, cmd //c, PowerShell, UTF-8 and code pages, long paths, killing process trees, line endings, .exe resolution. Use when a shell command behaves differently than on Linux or a Windows tool misreads its arguments.
---

# Windows from Git Bash

The shell tool runs Git Bash (MSYS2). Bash itself is POSIX, but most programs you call are native Windows programs.

## Paths

- Prefer `C:/Users/me/project` (forward slashes). Bash, the file tools and nearly every Windows program accept it.
- `/c/Users/me/project` is the same folder for bash and MSYS tools (ls, cat, find, sed); Git Bash converts it when it
  passes arguments to native programs, but not inside other strings (JSON, config files, `--opt=/c/x` is converted,
  `"x:/c/y"` may not be).
- Backslash paths must be quoted: `'C:\Users\me'`. Unquoted, bash eats the backslashes.
- `cygpath -w /c/x` → `C:\x`, `cygpath -u 'C:\x'` → `/c/x`, `cygpath -m` → `C:/x`.
- Arguments that start with `/` are rewritten as paths for native programs. To pass a literal `/flag` or `/x:y`, double
  the slash (`//flag`) or disable conversion for one command: `MSYS_NO_PATHCONV=1 tool /flag`.
- Spaces in paths (`C:/Program Files`) always need quotes.
- Long paths (> 260 chars): git needs `git config core.longpaths true`; deep `node_modules` may break old tools.

## Running Windows commands

- cmd built-ins (`dir`, `mklink`, `start`, `assoc`): `cmd //c "mklink /J link target"`.
- PowerShell: `powershell -NoProfile -NonInteractive -Command '...'` (single quotes so bash leaves `$` alone). For
  anything longer, write a `.ps1` file and run `powershell -NoProfile -ExecutionPolicy Bypass -File script.ps1`.
  `pwsh` is PowerShell 7 when installed.
- `where.exe name` lists every match on PATH (`which name` shows what bash will run).
- `.exe` is optional when calling programs, but required when checking for files (`test -f tool.exe`).
- `.bat` / `.cmd` scripts (npm, npx, yarn on some setups) run through cmd; quoting of `&`, `|`, `^`, `%` inside their
  arguments follows cmd rules. If an argument gets mangled, call it through `cmd //c` with explicit quoting, or use
  the `.exe` / node entry point directly.
- GUI programs (`start`, `explorer .`, `code .`) return at once; don't wait for them.

## Encoding

- Many Windows programs print in the OEM code page. If output shows mojibake: `chcp.com 65001 >/dev/null` first, or
  read a file the tool wrote instead of its console output.
- Python: `PYTHONUTF8=1 python script.py` (or `python -X utf8`) so `open()` and stdout use UTF-8 instead of cp1252.
- PowerShell 5 writes UTF-16 with `>` and `Out-File`; use `Set-Content -Encoding utf8` or `[IO.File]::WriteAllText`.
- Pass `encoding="utf-8"` explicitly when Python reads or writes text files.

## Line endings

- Keep a file's existing line endings. `file x.txt` shows CRLF; `dos2unix` / `unix2dos` convert.
- `sed -i` keeps `\r` at line ends: a pattern anchored with `$` may not match CRLF lines (use `\r\?$`).
- Shell scripts run by bash need LF; `.bat` / `.cmd` files need CRLF.
- Git may convert on checkout (`git config core.autocrlf`); compare with `git diff --ignore-cr-at-eol` when unsure.

## Processes

- `ps` shows only MSYS processes. For all processes: `tasklist //fi "imagename eq node.exe"`.
- Kill a process tree: `taskkill //pid 1234 //t //f`; by name: `taskkill //im node.exe //f` (careful: every one).
- Who holds a port: `netstat -ano | grep :3000`, then `tasklist //fi "pid eq <pid>"`.
- Background jobs of the shell tool: use `shell_output` / `shell_kill` rather than `kill`.
- A file "in use" error means a running process (often a dev server, an editor or the app being built) holds it.

## Misc

- Environment variables: `$USERPROFILE`, `$APPDATA`, `$LOCALAPPDATA`, `$TEMP` (Windows forms); `$HOME` is usually the
  same as `$USERPROFILE`.
- File names are case-insensitive but case-preserving; renaming only the case needs `git mv -f a A`.
- Reserved names (`con`, `nul`, `aux`, `prn`, `com1`) can't be files; use `/dev/null` in bash, `NUL` in cmd.
- Symlinks need Developer Mode or admin; junctions (`cmd //c mklink /J`) don't.
