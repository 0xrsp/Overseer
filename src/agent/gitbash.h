#pragma once
#include "core/types.h"

// Git for Windows' bin\bash.exe (the agent shell): HKLM / HKCU SOFTWARE\GitForWindows InstallPath, then
// %ProgramFiles%\Git, %ProgramW6432%\Git, %LocalAppData%\Programs\Git. UTF-8 path; false when not installed.
bool gitbash_find(char* out, u32 cap);
