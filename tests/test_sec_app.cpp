// Security checks of the GUI's helpers (project/paths.h): "Open file" on a file the agent wrote never runs it.
#include "project/paths.h"
#include "test.h"

TEST(test_sec_app_open_runs, "sec app: files whose open runs code are only revealed") {
    static const char* const RUNS[] = {
        "C:\\p\\run.bat", "C:\\p\\run.CMD", "C:\\p\\a.exe", "C:\\p\\x.js", "C:\\p\\x.vbs", "C:\\p\\x.hta", "C:\\p\\x.wsf",
        "C:\\p\\tool.py", "C:\\p\\tool.pyw", "C:\\p\\s.ps1", "C:\\p\\link.lnk", "C:\\p\\site.url", "C:\\p\\set.reg",
        "C:\\p\\help.chm", "C:\\p\\pkg.msi", "C:\\p\\x.scr", "C:\\p\\x.cpl", "C:\\p\\x.jar", "C:\\p\\x.library-ms",
        "C:\\p\\x.settingcontent-ms", "C:\\p\\x.appref-ms", "C:\\p\\x.theme", "C:\\p\\x.rdp", "C:\\p\\x.dll",
        "C:/p/x.bat",
        "C:\\p\\run.bat.", "C:\\p\\run.bat. . ", "C:\\p\\run.bat ",         // Windows drops trailing dots / spaces
        "C:\\p\\notes.txt:evil.exe", "C:\\p\\notes.txt:s",                     // alternate data streams
        "", nullptr,
    };
    for (const char* p : RUNS) CHECKF(path_runs_when_opened(p), "%s", p ? p : "(null)");
    static const char* const VIEWS[] = {
        "C:\\p\\README.md", "C:\\p\\src\\main.cpp", "C:\\p\\a.txt", "C:\\p\\data.json", "C:\\p\\img.png", "C:\\p\\doc.pdf",
        "C:\\p\\Makefile", "C:\\p\\.gitignore", "C:\\p\\run.bat.txt", "C:\\p\\x.exe\\file.txt", "C:\\p.bat\\notes",
        "C:\\p\\name.verylongextensionthatisnotreal",
    };
    for (const char* p : VIEWS) CHECKF(!path_runs_when_opened(p), "%s", p);
}
