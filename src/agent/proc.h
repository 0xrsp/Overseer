#pragma once
// Child processes with pipes, inside a kill-on-close Job object: proc_kill / proc_close end the whole process tree.
// Used by the shell tool and grep (ripgrep); MCP stdio servers and ACP agents reuse it.
//
//     Vec<char> cmd = {};
//     cmdline_arg(&cmd, rg_path); cmdline_arg(&cmd, "--version");
//     ProcOpts o = {}; o.cmdline = cmd.data; o.cwd = root;
//     Proc p;
//     if (proc_spawn(&p, &o, err, sizeof(err))) {
//         i32 code; proc_wait(&p, 5000, &code); proc_wait_output(&p, 1000);
//         proc_take(&p, &text); proc_close(&p);
//     }
// A Proc must not move after proc_spawn (its reader threads point into it).
#include "core/vec.h"

// Captured output since the last take: the first head_cap and the last tail_cap bytes (bounded memory whatever the
// child prints).
struct OutCap {
    char* head;
    u32 head_len, head_cap;
    char* tail;                 // ring buffer
    u32 tail_pos, tail_len, tail_cap;
    u64 total;                  // bytes since the last take
};

enum ProcFlags : u32 {
    PROC_STDIN_PIPE = 1,        // stdin is a pipe (proc_write / proc_close_stdin); else NUL
    PROC_STDERR_SEPARATE = 2,   // stderr is its own stream (Proc.err, on_err); else merged into stdout
    PROC_NO_CAPTURE = 4,        // output only goes to the callbacks (no OutCap)
};

typedef void (*ProcOutputFn)(void* user, const char* bytes, u32 len);    // called on a reader thread

struct ProcOpts {
    const char* cmdline;        // UTF-8 command line (build it with cmdline_arg)
    const char* cwd;            // null = inherit
    const char* path_prepend;   // directory put first on PATH; may be null
    const char* const* env;     // extra / overriding "NAME=value" entries; may be null
    u32 env_count;
    u32 flags;                  // ProcFlags
    u32 head_cap, tail_cap;     // capture per stream (0 = 30 KB each)
    ProcOutputFn on_out, on_err;
    void* user;
    u32 reader_stack;           // reader threads' stack reservation in bytes (0 = 64 KB); callbacks doing real work
                                // (protocol handlers, file I/O) need more
};

struct ProcStream {
    void* pipe;                 // read end
    void* thread;
    void* lock;                 // SRWLOCK storage (guards cap)
    OutCap cap;
    bool capture;
    ProcOutputFn fn;
    void* user;
};

struct Proc {
    void* process;
    void* job;
    void* in;                   // stdin write end (PROC_STDIN_PIPE)
    u32 pid;
    ProcStream out, err;
};

// A bare program name ("cmd.exe") is looked up without the current directory (app folder, System32, Windows, PATH);
// children get NoDefaultCurrentDirectoryInExePath=1 so cmd.exe / Node don't run programs from their working folder.
bool proc_spawn(Proc* p, const ProcOpts* o, char* err, u32 cap);
// Waits up to `ms` for the process to exit (not its children). True when it has exited (exit code stored).
bool proc_wait(Proc* p, u32 ms, i32* exit_code);
// Waits up to `ms` for the output pipes to close (every process holding them exited). True when drained.
bool proc_wait_output(Proc* p, u32 ms);
// Appends the output captured since the last take (head, an omission note, tail) and resets the capture.
void proc_take(Proc* p, Vec<char>* out, bool err_stream = false);
bool proc_write(Proc* p, const void* data, u32 len);
void proc_close_stdin(Proc* p);
void proc_kill(Proc* p);        // terminates the whole job
// True when a process in the job (the child or anything it started) runs one of these programs: base names
// ("bash.exe"), case-insensitive. Looks at the first 256 processes.
bool proc_job_runs_any(const Proc* p, const char* const* exe_names, u32 n);
// Kills what is still running, joins the reader threads and frees everything. Safe on a zeroed Proc.
void proc_close(Proc* p);

// Appends one argument to a command line, quoted per the MSVC / CommandLineToArgvW rules.
void cmdline_arg(Vec<char>* cmd, const char* arg);
// The same for a line cmd.exe parses first (a .cmd / .bat run through "cmd /s /c"): arguments holding cmd's
// operators (& | < > ^ ( )) are quoted too, so they stay text. False (nothing appended) for an argument cmd can't
// pass through unchanged: '"' (ends the quoting), '%' / '!' (variables expand even inside quotes), line breaks.
bool cmdline_arg_cmd(Vec<char>* cmd, const char* arg);
// `name` ("rg.exe") in bin_dir (may be null), else on PATH. UTF-8 full path.
bool proc_find_exe(const char* name, const char* bin_dir, char* out, u32 cap);
