// Security checks of the GUI's helpers: "Open file" on a file the agent wrote never runs it (ui_open_file uses
// zc/pathsafe.h path_opens_as_program; these pin the types ADE relies on).
#include "zc/pathsafe.h"
#include "test.h"

TEST(test_sec_app_open_runs, "sec app: files whose open runs code are only revealed") {
    static const char* const RUNS[] = {
        "C:\\p\\run.bat", "C:\\p\\run.CMD", "C:\\p\\a.exe", "C:\\p\\x.js", "C:\\p\\x.vbs", "C:\\p\\x.hta", "C:\\p\\x.wsf",
        "C:\\p\\tool.py", "C:\\p\\tool.pyw", "C:\\p\\s.ps1", "C:\\p\\link.lnk", "C:\\p\\site.url", "C:\\p\\set.reg",
        "C:\\p\\help.chm", "C:\\p\\pkg.msi", "C:\\p\\x.scr", "C:\\p\\x.cpl", "C:\\p\\x.jar", "C:\\p\\x.library-ms",
        "C:\\p\\x.settingcontent-ms", "C:\\p\\x.appref-ms", "C:\\p\\x.theme", "C:\\p\\x.rdp", "C:\\p\\x.dll",
        "C:/p/x.bat",
        // ADE's former list: everything in it is still refused.
        "C:\\p\\x.wsc", "C:\\p\\x.psc1", "C:\\p\\x.php", "C:\\p\\x.lua", "C:\\p\\x.tcl", "C:\\p\\x.hlp", "C:\\p\\x.mda",
        "C:\\p\\x.ax", "C:\\p\\x.sh", "C:\\p\\x.iqy", "C:\\p\\x.slk", "C:\\p\\x.sct", "C:\\p\\x.deskthemepack",
        "C:\\p\\x.vsix", "C:\\p\\x.jnlp", "C:\\p\\x.pyzw",
        // Handled by a COM class (x.{3050f4d8-...} runs as an HTA), disk images, macro / legacy Office documents.
        "C:\\p\\x.{3050f4d8-98B5-11CF-BB82-00AA00BDCE0B}", "C:\\p\\x.iso", "C:\\p\\x.vhdx", "C:\\p\\x.docm",
        "C:\\p\\x.xls",
        "C:\\p\\run.bat.", "C:\\p\\run.bat. . ", "C:\\p\\run.bat ",         // Windows drops trailing dots / spaces
        "C:\\p\\notes.txt:evil.exe", "C:\\p\\notes.txt:s",                     // alternate data streams
        "C:\\p\\Makefile", "C:\\p.bat\\notes",                                 // no extension: not opened either
        "", nullptr,
    };
    for (const char* p : RUNS) CHECKF(path_opens_as_program(p), "%s", p ? p : "(null)");
    static const char* const VIEWS[] = {
        "C:\\p\\README.md", "C:\\p\\src\\main.cpp", "C:\\p\\a.txt", "C:\\p\\data.json", "C:\\p\\img.png", "C:\\p\\doc.pdf",
        "C:\\p\\.gitignore", "C:\\p\\run.bat.txt", "C:\\p\\x.exe\\file.txt", "C:\\p\\name.verylongextensionthatisnotreal",
    };
    for (const char* p : VIEWS) CHECKF(!path_opens_as_program(p), "%s", p);
}
