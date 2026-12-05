// Security: a multi-acc-ade.ini next to the exe (it decides which programs run) is used only when it can be trusted
// (project/paths.h, zc/filetrust.h).
#include "project/paths.h"
#include "zc/filetrust.h"
#include "zc/str.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static bool write_zone(const char* path8, const char* text) {
    char ads[PATH_CAP];
    snprintf(ads, sizeof(ads), "%s:Zone.Identifier", path8);
    wchar_t w[PATH_CAP];
    if (!wide_from_utf8(w, PATH_CAP, ads)) return false;
    HANDLE f = CreateFileW(w, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    const bool ok = file_write_all(f, text, strlen(text));
    CloseHandle(f);
    return ok;
}

TEST(test_sec_portable_ini, "sec: a portable ini from the internet is ignored") {
    char dir[PATH_CAP], ini[PATH_CAP], ads[PATH_CAP], why[256];
    test_temp_path8("portable", dir, sizeof(dir));
    CHECK(dir_create_all(dir));
    CHECK(path_join(ini, sizeof(ini), dir, "multi-acc-ade.ini"));
    CHECK(file_write_atomic(ini, "[General]\n", 10));
    snprintf(ads, sizeof(ads), "%s:Zone.Identifier", ini);
    paths_set_portable_dir(dir);

    // Mark of the Web (extracted from a downloaded zip): the per-user folder, with the reason for Settings > About.
    CHECK(write_zone(ini, "[ZoneTransfer]\r\nZoneId=3\r\nHostUrl=https://example.invalid/x.zip\r\n"));
    paths_init(nullptr, nullptr, true);
    CHECKF(_stricmp(paths_config_dir(), dir) != 0, "%s", paths_config_dir());
    CHECKF(strstr(paths_portable_rejected(), "Mark of the Web"), "%s", paths_portable_rejected());

    // Without the mark it is used exactly when the library trusts it (the temp folder's ACL decides the rest).
    CHECK(file_delete(ads));
    paths_init(nullptr, nullptr, true);
    const bool trusted = filetrust_portable_check(ini, why, sizeof(why), nullptr);
    CHECKF((_stricmp(paths_config_dir(), dir) == 0) == trusted, "%s (trusted %d: %s)", paths_config_dir(), trusted, why);
    CHECK(!paths_portable_rejected()[0] == trusted);

    // No ini there: nothing to report.
    CHECK(file_delete(ini));
    paths_init(nullptr, nullptr, true);
    CHECK(_stricmp(paths_config_dir(), dir) != 0 && !paths_portable_rejected()[0]);

    paths_set_portable_dir(nullptr);
    char scratch[PATH_CAP];
    paths_init(test_temp_path8("portable-data", scratch, sizeof(scratch)), nullptr, true);
}
