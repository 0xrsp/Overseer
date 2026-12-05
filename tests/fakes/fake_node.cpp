// Fake node.exe for harness detection tests: `-p process.execPath` prints the text of node-real.txt beside the exe
// (a version-manager shim reporting the real node it runs), or its own path when there is none.
#include <windows.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char** argv) {
    if (argc < 3 || strcmp(argv[1], "-p") || strcmp(argv[2], "process.execPath")) return 1;
    char self[MAX_PATH];
    const DWORD n = GetModuleFileNameA(nullptr, self, MAX_PATH);
    if (!n || n >= MAX_PATH) return 1;
    char real[MAX_PATH];
    strcpy_s(real, self);
    if (char* slash = strrchr(real, '\\')) strcpy_s(slash + 1, MAX_PATH - (slash + 1 - real), "node-real.txt");
    if (FILE* f = fopen(real, "rb")) {
        char text[1024];
        const size_t got = fread(text, 1, sizeof(text) - 1, f);
        fclose(f);
        text[got] = 0;
        fputs(text, stdout);
    } else {
        puts(self);
    }
    return 0;
}
