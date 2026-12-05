// Fake GitHub CLI for the pull request CI watch tests (agent/prwatch.h): `gh pr view ...` prints the text of the
// ADE_FAKE_GH_OUT environment variable; anything else (or no answer set) fails the way gh does, on stderr.
#include <windows.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char** argv) {
    if (argc < 3 || strcmp(argv[1], "pr") || strcmp(argv[2], "view")) {
        fputs("unknown command\n", stderr);
        return 1;
    }
    static char out[64 * 1024];
    const DWORD n = GetEnvironmentVariableA("ADE_FAKE_GH_OUT", out, sizeof(out));
    if (!n || n >= sizeof(out)) {
        fputs("HTTP 404: Not Found\n", stderr);
        return 1;
    }
    fwrite(out, 1, n, stdout);
    return 0;
}
