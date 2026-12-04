// Model catalog merge / filter / cache format (app/model_catalog_merge.cpp, compiled in here: the test runner doesn't
// link src/app).
#include "app/model_catalog_merge.cpp"
#include "core/str.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

namespace {
const ModelCaps CAT_ROWS[] = {
    { "zz-alpha", "Alpha", PROV_COMPAT, EK_NONE, 0, 0, 1000, 100, 50, 0, 0, 0, 0, 0 },
    { "zz-beta", "Beta", PROV_COMPAT, EK_NONE, 0, 0, 1000, 100, 50, 0, 0, 0, 0, 0 },
    { "zz-old", "Old", PROV_COMPAT, EK_NONE, 0, 0, 1000, 100, 50, MF_DEPRECATED, 0, 0, 0, 0 },
};

ModelInfo info(const char* id, const char* name = "", u32 ctx = 0, u32 out = 0) {
    ModelInfo m = {};
    str_copy(m.id, sizeof(m.id), id);
    str_copy(m.name, sizeof(m.name), name);
    m.context = ctx;
    m.max_output = out;
    return m;
}

u32 find(const CatalogEntry* e, u32 n, const char* id) {
    for (u32 i = 0; i < n; ++i)
        if (!strcmp(e[i].caps->id, id)) return i;
    return ~0u;
}
}  // namespace

// The rows above aren't registered with MODELS_REGISTER (they'd leak into other tests): model_find for PROV_COMPAT
// sees only the real tables, which have no compat rows, so table matching is exercised with a real provider below.
TEST(test_catalog_merge_basic, "catalog: merge order, listed flags, deprecated rows") {
    const ModelCaps* table[] = { &CAT_ROWS[0], &CAT_ROWS[1], &CAT_ROWS[2] };
    ModelCaps scratch[8];
    CatalogEntry out[8];
    CatalogMergeIn in = {};
    in.provider = PROV_COMPAT;
    in.table = table;
    in.table_count = 3;
    // Not fetched: every table row, none listed, deprecated last.
    u32 n = catalog_merge(&in, scratch, out, 8);
    CHECKF(n == 3, "n=%u", n);
    CHECK(out[0].caps == &CAT_ROWS[0] && out[1].caps == &CAT_ROWS[1] && out[2].caps == &CAT_ROWS[2]);
    CHECK(!out[0].listed && !out[2].listed);

    // Fetched: API-only ids after the table rows, unlisted deprecated rows dropped, unwanted ids skipped.
    const ModelInfo api[] = { info("llama4:70b", "Llama 4 70B", 131072, 8192), info("nomic-embed-text"), info("qwen3-coder"),
                              info("llama4:70b") };
    in.api = api;
    in.api_count = 4;
    in.fetched = true;
    n = catalog_merge(&in, scratch, out, 8);
    CHECKF(n == 4, "n=%u", n);
    CHECK(out[0].caps == &CAT_ROWS[0] && out[1].caps == &CAT_ROWS[1]);
    CHECK(!strcmp(out[2].caps->id, "llama4:70b") && out[2].listed && (out[2].caps->flags & MF_FROM_API));
    CHECK(!strcmp(out[2].caps->name, "Llama 4 70B") && out[2].caps->context == 131072 && out[2].caps->max_output == 8192);
    CHECK(out[2].caps->default_output <= 8192);
    CHECK(!strcmp(out[3].caps->id, "qwen3-coder") && !strcmp(out[3].caps->name, "qwen3-coder"));
    CHECK(find(out, n, "nomic-embed-text") == ~0u && find(out, n, "zz-old") == ~0u);

    // Cap respected.
    n = catalog_merge(&in, scratch, out, 3);
    CHECK(n == 3);
}

TEST(test_catalog_merge_table, "catalog: API ids matching table rows and snapshots") {
    const ModelCaps* rows[CATALOG_MAX];
    const u32 count = model_list(PROV_ANTHROPIC, rows, CATALOG_MAX);
    CHECK(count >= 2);
    if (count < 2) return;
    // An exact id and a dated snapshot of the first two rows, an unknown model and its own snapshot.
    char snap[96];
    str_copy(snap, sizeof(snap), rows[1]->id);
    str_append(snap, sizeof(snap), "-20261001");
    const ModelInfo api[] = { info(rows[0]->id), info(snap), info("claude-new-9"), info("claude-new-9-20270101"),
                              info("claude-new-9@2027-01-01") };
    ModelCaps scratch[CATALOG_MAX];
    CatalogEntry out[CATALOG_MAX];
    CatalogMergeIn in = {};
    in.provider = PROV_ANTHROPIC;
    in.table = rows;
    in.table_count = count;
    in.api = api;
    in.api_count = 5;
    in.fetched = true;
    const u32 n = catalog_merge(&in, scratch, out, CATALOG_MAX);
    CHECK(out[0].caps == rows[0] && out[0].listed);
    CHECK(out[1].caps == rows[1] && out[1].listed);
    const u32 i = find(out, n, "claude-new-9");
    CHECK(i != ~0u && out[i].listed && (out[i].caps->flags & MF_FROM_API) && out[i].caps->effort_kind == EK_ANTHROPIC);
    CHECK(find(out, n, "claude-new-9-20270101") == ~0u && find(out, n, "claude-new-9@2027-01-01") == ~0u);
    CHECK(find(out, n, snap) == ~0u);       // the snapshot shows as its table row
    // Synthesized rows come before deprecated table rows, after the current ones.
    for (u32 k = 0; k < n; ++k)
        if (out[k].caps->flags & MF_DEPRECATED) CHECK(k > i);
}

TEST(test_catalog_filter, "catalog: unwanted model ids") {
    CHECK(catalog_id_wanted(PROV_OPENAI, "gpt-6.2"));
    CHECK(!catalog_id_wanted(PROV_OPENAI, "text-embedding-3-large"));
    CHECK(!catalog_id_wanted(PROV_OPENAI, "gpt-realtime"));
    CHECK(!catalog_id_wanted(PROV_OPENAI, "gpt-image-2"));
    CHECK(!catalog_id_wanted(PROV_OPENAI, "whisper-1"));
    CHECK(!catalog_id_wanted(PROV_OPENAI, "TTS-1-HD"));
    CHECK(catalog_id_wanted(PROV_GOOGLE, "gemini-3-pro"));
    CHECK(!catalog_id_wanted(PROV_GOOGLE, "gemini-2.5-flash-image"));
    CHECK(!catalog_id_wanted(PROV_GOOGLE, "gemini-2.5-flash-preview-tts"));
    CHECK(catalog_id_wanted(PROV_ANTHROPIC, "claude-opus-5-5"));
    CHECK(catalog_id_wanted(PROV_COMPAT, "llama4:70b") && !catalog_id_wanted(PROV_COMPAT, "nomic-embed-text"));
    CHECK(!catalog_id_wanted(PROV_COMPAT, "") && !catalog_id_wanted(PROV_COMPAT, nullptr));
}

TEST(test_catalog_cache, "catalog: cache file round trip and malformed lines") {
    const ModelInfo rows[] = { info("m-1", "Model\tOne\n", 1000, 10), info("m-2", "", 0, 0) };
    Vec<char> text = {};
    catalog_cache_write(7, rows, 2, &text);
    catalog_cache_write(9, rows, 1, &text);
    const char junk[] = "bad line\n0\tx\ty\t1\t2\n5\t\tname\t1\t2\n5\tid\tname\t1\n5\tid\tname\t1\t2\t3\n5\tid\tname\tx\t2\n"
                        "99999999999\tid\tn\t1\t2\n6\tok\tOK\t3\t4\r\n";
    vec_append(&text, junk, (u32)strlen(junk));
    Vec<CatalogCacheRow> out = {};
    catalog_cache_parse(text.data, text.count, &out, 100);
    CHECKF(out.count == 4, "count=%u", out.count);
    if (out.count == 4) {
        CHECK(out.data[0].account == 7 && !strcmp(out.data[0].m.id, "m-1") && !strcmp(out.data[0].m.name, "Model One ") &&
              out.data[0].m.context == 1000 && out.data[0].m.max_output == 10);
        CHECK(out.data[1].account == 7 && !strcmp(out.data[1].m.id, "m-2") && !out.data[1].m.name[0]);
        CHECK(out.data[2].account == 9);
        CHECK(out.data[3].account == 6 && !strcmp(out.data[3].m.id, "ok") && out.data[3].m.max_output == 4);
    }
    out.count = 0;
    catalog_cache_parse(text.data, text.count, &out, 2);
    CHECK(out.count == 2);
    // Over-long ids are rejected, truncated text never read past the buffer.
    char longline[300];
    memset(longline, 'a', sizeof(longline));
    memcpy(longline, "3\t", 2);
    out.count = 0;
    catalog_cache_parse(longline, sizeof(longline), &out, 10);
    CHECK(out.count == 0);
    vec_free(&out);
    vec_free(&text);
}
