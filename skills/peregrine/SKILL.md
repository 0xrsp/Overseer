---
name: peregrine
description: Reverse engineering with Peregrine, the bundled disassembler, decompiler and x64 emulator (mcp__peregrine__* tools) - open a binary, triage it, find and decompile functions, annotate, emulate, patch, unpack, diff builds. Use for any task about what a binary does or how it works - exe, dll, sys, .so, .dylib, .o / .lib, firmware, .NET / Java / Android / Wasm / Python bytecode, installers and packers.
---

# Reverse engineering with Peregrine

Peregrine is bundled with the app. Its 129 commands are reached through four tools of the `peregrine` MCP server:

| Tool | Runs | Permission |
|---|---|---|
| `mcp__peregrine__help` | lists every command by tool; `{"tools": ["decompile"]}` returns a command's arguments | read-only |
| `mcp__peregrine__query` | read-only commands: analysis, navigation (`open_binary`), the emulator sandbox | read-only |
| `mcp__peregrine__edit` | annotation database edits: rename, comments, types, define, patches, undo / redo, save | like a file edit |
| `mcp__peregrine__export` | commands that write files: `export_patched`, `extract_members`, `emu_dump`, projects, text exports given an `output` | asks unless in full mode |

Every call is `{"tool": "<command>", "args": {...}}`. A command sent to the wrong tool is refused with the name of the
right one. Check a command's arguments with `help` before its first use rather than guessing.

Each chat has its own Peregrine process: the open program, emulator sessions and the undo history persist between
calls (it closes after 15 idle minutes; if a result says it restarted, open the binary again). Subagents share it.
If the `peregrine` MCP tools aren't in your tool list, the server is opt-in in Overseer: enable it with `ade` `act`
`{"tool": "settings_set", "args": {"peregrine": true}}` (applies to new chats / `chat_new`, and on the next turn for
reloadable harness chats), or run `peregrine-cli <command> <file> [args] [--json]` directly from the shell
(`peregrine-cli help`).

## Rules

1. **Open the target first**: `query {"tool": "open_binary", "args": {"path": "C:/abs/path/app.exe"}}`. Absolute paths
   only. Containers (zip, apk, fat Mach-O, installers, PyInstaller, ...): `list_members` first, then open with
   `member` (`!` between nesting levels: `app.xapk!base.apk!classes.dex`). Raw blobs: `format: "raw"`, `arch`
   (`x86-16`, `x86`, `x64`), `base`, `entry`. Unity IL2CPP: `metadata` when `global-metadata.dat` isn't next to the
   binary.
2. **Addresses** are strings: hex VAs (`"0x140001000"`) or names (exports, imports, `sub_<va>`, user names).
3. **Paging**: lists default to 100 rows; follow `next_cursor`, and narrow with `filter` / `from` / `to` before paging
   through big tables. Any command takes `json: true` for structured output; the default compact text is cheaper.
4. **Annotations**: record findings as you go (`edit`: `rename`, `rename_variable`, `set_comment`,
   `set_function_type`, `define_type`); later decompiles read better. Edits are tagged as the agent's and undoable;
   `save` writes the `.pgdb` database (normally in `%LOCALAPPDATA%\peregrine\db`; Peregrine's GUI can be set to keep
   it next to the binary instead). The user's Peregrine GUI opens the same database, with your edits in it.
5. The binary itself is never modified: patches live in the database until `export_patched` writes a new file.

## Workflows

**Triage**: `open_binary` → `program_info` (format, arch, entry, sections) → `manifest` (versions, dependencies,
embedded payloads) → `list_imports` / `list_exports` / `list_dynamic_imports` (GetProcAddress / dlsym, API hashing)
→ `list_strings {filter}` or `search_strings` → `list_crypto`, `list_syscalls` for quick signal.

**Understanding a function**: find it (`list_functions {filter}`, `search_names`, `xrefs {address}` of a string or
import) → `get_callers` / `get_callees` / `get_callgraph` for context → `decompile {address}` (`inline: "none"` /
`"small"`; `il: "ssa"` when the C looks wrong) → `disassemble {address, func: true}`, `get_cfg`, `get_frame`,
`read_bytes`, `show_data` for exact details. Debug info: `pdb_info`, `get_locals`, `source_lines`. C++:
`list_classes`, `class_info`, `list_vtables`, `rtti_types` (edit: synthesizes structs).

**Types**: bundled Win32 / UCRT / POSIX / UEFI / Darwin libraries (`list_types`, `get_type`, `get_prototype`); add
your own with `define_type` / `parse_header`, then `set_function_type`, `apply_type`, `set_stack_var`, `set_equate`.

**Managed / bytecode**: .NET, Java / Android, Wasm and Python decompile with the same `decompile`; plus `metadata
{table}`, `list_classes`, `list_resources`, `android_xml`, `il2cpp_info`, `runtime_metadata`.

**Emulation** (x64; nothing runs on the host CPU or OS):
- One function (string decryption, hashes, computed jump targets): `emu_call {function, args, stub}`. `args`:
  comma-separated integers, names, `buf:N`, `str:text`, `wstr:text`, `hex:0011...`. `stub`: `name=value`,
  `dll!name=value`. Inspect with `emu_regions`, `emu_trace`.
- A whole Windows x64 program in the sandbox (real system DLLs on emulated system calls, virtual file system /
  registry / network): `emu_run {report: true, trace: "api"}`.
- Interactive (unpacking, debugging): `emu_start` / `emu_start_process` → `emu_bp`, `emu_continue`, `emu_run_to`,
  `emu_step*`, `emu_state`, `emu_read`, `emu_calls` → `emu_apply_targets` (edit) feeds resolved targets back,
  `emu_dump` (export) writes unpacked memory as a PE → `emu_close`.

**Patching**: `assemble` to check the encoding → `patch {address, data, asm: true}` / `patch_nop` / `patch_invert` /
`patch_always` / `patch_never` (edit) → `list_patches` → `export_patched {output}` (export).

**Two versions / many binaries**: `diff`, `diff_function`, `port_annotations {other}` (edit with `apply`); projects
(`project_create` / `project_add`, export) link binaries through imports: `list_programs`, `open_program`,
`resolve_import`, `xrefs {project: true}`.

## Reporting

Report findings with addresses and names (`sub_140012A30` → what you renamed it to), quote only the decompiled lines
that matter, and say what you verified (emulated, cross-referenced) versus inferred.
