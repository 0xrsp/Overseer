#pragma once
// Where everything lives on disk (DESIGN.md §13). Call paths_init once at start-up (UI thread) before anything reads
// or writes files; the getters are read-only afterwards (they init with defaults when nobody called paths_init).
//
//   config dir   <exe dir> when a portable multi-acc-ade.ini sits next to the exe and passes
//                filetrust_portable_check (zc/filetrust.h), else %APPDATA%\multi-acc-ade:
//                multi-acc-ade.ini, instructions.md, accounts.ini, projects.ini, scratchpad.txt
//   data dir     %LOCALAPPDATA%\multi-acc-ade: sessions\<project>, checkpoints\<session>, harness\<account>, tools,
//                chats\<session> (scratch folders of project-less chats), usage.ini
//   --data-dir   replaces both folders and switches the credential prefix to a scratch one
//   --ini <file> only moves the ini (instructions.md goes beside it); --ini none: no ini, nothing saved
#include "zc/fileio.h"
#include "zc/fnv.h"

// All arguments are UTF-8; null / "" = not given.
void paths_init(const char* data_dir, const char* ini_path, bool ini_none);

const char* paths_config_dir();
const char* paths_data_dir();
const char* paths_ini_file();       // "" with --ini none
bool paths_ini_none();
// A --data-dir run: programs we start keep their own data under the data dir too (Peregrine's databases).
bool paths_scratch();
// Credential Manager target prefix: "multi-acc-ade/", or "multi-acc-ade-scratch/<hash of the data dir>/" with
// --data-dir so scratch runs never see the user's secrets. Pass it to acct_set_cred_prefix.
const char* paths_cred_prefix();
// Why a multi-acc-ade.ini next to the exe was ignored (downloaded from the internet, other users can change it or
// its folder; the per-user folder is used instead), "" when there was none or it was used.
const char* paths_portable_rejected();
// Tests: the folder paths_init looks in for a portable ini instead of the exe's (null: the exe's again).
void paths_set_portable_dir(const char* dir);

// A file in the config / data folder (the folder is created). False when the path doesn't fit.
bool paths_config_file(const char* name, char* out, u32 cap);
bool paths_data_file(const char* name, char* out, u32 cap);
// Per-item folders, created on demand. Ids must be safe file names (path_id_ok), else false.
bool paths_sessions_dir(const char* project_id, char* out, u32 cap);
bool paths_checkpoints_dir(const char* session_id, char* out, u32 cap);
bool paths_harness_dir(u32 account_id, char* out, u32 cap);
bool paths_tools_dir(char* out, u32 cap);
// <data dir>\chats: parent of the chats' scratch folders (project/chats.h). Not created here.
bool paths_chats_dir(char* out, u32 cap);

// A dev build: the exe runs from a simpbuild build folder (.sb_log beside it; packages never contain it). It
// shares settings, accounts and sessions with an installed Overseer but keeps its own browser profile and instance
// slot, so both can run at once.
bool paths_dev_build();
// <data dir>rowser (CEF's root cache folder), or browser-dev for a dev build: CEF allows one process per folder.
// Not created here.
bool paths_browser_dir(char* out, u32 cap);

// Ids that become file / folder names: 1..64 chars of [A-Za-z0-9_.-], not starting with '.'.
bool path_id_ok(const char* id);
