#pragma once
// Minimal test harness: self-registering tests and CHECK macros that count and report failures.
//     TEST(test_sse_basic, "net: SSE basic") { CHECK(...); CHECKF(a == b, "got %u", a); }
// New test files (tests/*.cpp) need no other edit. Run: ade-tests [filter] [-v]
// Rules: tests never call real provider APIs or spend tokens, never touch the user's accounts / settings (use
// test_temp_path and test_cred_prefix()), start only non-elevated processes.
#include "core/types.h"

extern u32 g_checks, g_failures;
extern bool g_verbose;

void check_failed(const char* file, int line, const char* fmt, ...);

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) check_failed(__FILE__, __LINE__, "%s", #cond);     \
    } while (0)

#define CHECKF(cond, ...)                                               \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) check_failed(__FILE__, __LINE__, __VA_ARGS__);     \
    } while (0)

struct TestReg {
    const char* name;
    void (*fn)();
    TestReg* next;
};
void test_register(TestReg* r);
struct TestAutoReg {
    TestAutoReg(TestReg* r) { test_register(r); }
};
#define TEST(fn_name, label)                                            \
    static void fn_name();                                              \
    static TestReg fn_name##_reg = { label, fn_name, nullptr };         \
    static TestAutoReg fn_name##_auto(&fn_name##_reg);                  \
    static void fn_name()

// Scratch directory for files a test writes (created on demand, unique per run): %TEMP%\ade-tests-<pid>.
// Returns `name` joined to it (UTF-16).
const wchar_t* test_temp_path(const wchar_t* name, wchar_t* buf, u32 cap);
// Same, UTF-8.
const char* test_temp_path8(const char* name, char* buf, u32 cap);
// Credential Manager prefix for tests: "multi-acc-ade-test/<pid>/" (unique per run, so test runs in parallel
// worktrees never delete each other's secrets).
const char* test_cred_prefix();
// Path of the GUI exe (for tests that start it with a helper flag).
const wchar_t* test_gui_exe();
// tests/data/<name> (UTF-8): recorded provider streams and other fixtures.
const char* test_data_path(const char* name, char* buf, u32 cap);
// Reads a whole file into a malloc'ed NUL-terminated buffer (free with free()); null when missing.
char* test_read_file(const char* path8, u32* len);
