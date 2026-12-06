// The ACP session id of a harness session, kept beside its checkpoints ("harness.txt": v1, account, harness,
// ACP session id; one per line) so a reopened session can continue it with session/load.
#include "agent/harness_models.h"
#include "zc/fileio.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/paths.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool store_path(const char* session_id, char* out, u32 cap) {
    char dir[PATH_CAP];
    return paths_checkpoints_dir(session_id, dir, sizeof(dir)) && path_join(out, cap, dir, "harness.txt");
}

bool hstore_load(const char* session_id, u32 account, u8 harness, char* acp_sid, u32 cap) {
    acp_sid[0] = 0;
    char path[PATH_CAP];
    if (!store_path(session_id, path, sizeof(path))) return false;
    u32 len = 0;
    char* text = file_read_all(path, 4096, &len);
    if (!text) return false;
    char ver[8] = "", sid[200] = "";
    unsigned acc = 0, h = 0;
    const bool ok = sscanf_s(text, "%7s %u %u %199s", ver, (unsigned)sizeof(ver), &acc, &h, sid, (unsigned)sizeof(sid)) == 4 &&
                    !strcmp(ver, "v1") && acc == account && h == harness && sid[0];
    free(text);
    if (ok) str_copy(acp_sid, cap, sid);
    return ok;
}

void hstore_save(const char* session_id, u32 account, u8 harness, const char* acp_sid) {
    char path[PATH_CAP];
    if (!store_path(session_id, path, sizeof(path))) return;
    // Agent session ids are opaque: keep them only when they are one printable token.
    for (const char* c = acp_sid; *c; ++c)
        if ((u8)*c <= ' ' || (u8)*c >= 0x7F) return;
    Vec<char> data = {};
    buf_printf(&data, "v1\n%u\n%u\n%s\n", account, (unsigned)harness, acp_sid);
    if (data.data) file_write_atomic(path, data.data, data.count);
    vec_free(&data);
}

void hstore_clear(const char* session_id) {
    char path[PATH_CAP];
    if (store_path(session_id, path, sizeof(path))) file_delete(path);
}
