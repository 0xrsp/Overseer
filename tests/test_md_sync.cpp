// Unit tests for Markdown source-line tracking and middle-of-viewport split scroll sync.
#include "test.h"
#include "text/markdown.h"
#include "text/md_sync.h"
#include <math.h>
#include <string.h>

static bool nearf(f32 a, f32 b, f32 eps = 1.0f) { return fabsf(a - b) <= eps; }

TEST(test_md_block_src_lines, "md_sync: markdown parser records exact source line ranges") {
    const char* src =
        "# Title\n"                // line 0
        "\n"                       // line 1
        "First para line 1\n"      // line 2
        "First para line 2\n"      // line 3
        "\n"                       // line 4
        "```cpp\n"                 // line 5
        "int x = 1;\n"             // line 6
        "int y = 2;\n"             // line 7
        "```\n"                    // line 8
        "\n"                       // line 9
        "| A | B |\n"              // line 10
        "| - | - |\n"              // line 11
        "| 1 | 2 |\n"              // line 12
        "| 3 | 4 |\n"              // line 13
        "\n"                       // line 14
        "Setext\n"                 // line 15
        "------\n"                 // line 16
        "\n"                       // line 17
        "- item a\n"               // line 18
        "- item b\n";              // line 19
    MdDoc d = {};
    CHECK(md_parse(&d, src, (u32)strlen(src)));
    const MdBlock* doc = md_block(&d, 0);
    CHECK(doc && doc->src_line == 0 && doc->src_end_line == 20);

    u32 id = doc->first_child;
    const MdBlock* h1 = md_block(&d, id);
    CHECK(h1 && h1->kind == MD_HEADING && h1->src_line == 0 && h1->src_end_line == 1);

    id = h1->next;
    const MdBlock* p = md_block(&d, id);
    CHECK(p && p->kind == MD_PARAGRAPH && p->src_line == 2 && p->src_end_line == 4);

    id = p->next;
    const MdBlock* code = md_block(&d, id);
    CHECK(code && code->kind == MD_CODE && code->src_line == 5 && code->src_end_line == 9);

    id = code->next;
    const MdBlock* tbl = md_block(&d, id);
    CHECK(tbl && tbl->kind == MD_TABLE && tbl->src_line == 10 && tbl->src_end_line == 14);
    const MdBlock* r0 = md_block(&d, tbl->first_child);
    const MdBlock* r1 = md_block(&d, r0->next);
    const MdBlock* r2 = md_block(&d, r1->next);
    CHECK(r0 && r0->src_line == 10 && r0->src_end_line == 12);
    CHECK(r1 && r1->src_line == 12 && r1->src_end_line == 13);
    CHECK(r2 && r2->src_line == 13 && r2->src_end_line == 14);

    id = tbl->next;
    const MdBlock* h2 = md_block(&d, id);
    CHECK(h2 && h2->kind == MD_HEADING && h2->src_line == 15 && h2->src_end_line == 17);

    id = h2->next;
    const MdBlock* lst = md_block(&d, id);
    CHECK(lst && lst->kind == MD_LIST && lst->src_line == 18 && lst->src_end_line == 20);
    const MdBlock* li0 = md_block(&d, lst->first_child);
    const MdBlock* li1 = md_block(&d, li0->next);
    CHECK(li0 && li0->src_line == 18 && li0->src_end_line == 19);
    CHECK(li1 && li1->src_line == 19 && li1->src_end_line == 20);

    md_free(&d);
}

TEST(test_md_sync_middle_anchor, "md_sync: middle-of-viewport anchor aligns uneven sections bidirectionally") {
    // Section A: dense raw (0..1000) -> tall preview (0..2200) (e.g. big headings + tall tables)
    // Section B: tall raw (1000..3000) -> compact preview (2200..3000)
    // Total doc: raw_total = 3200, prev_total = 3200; view_h = 600 -> raw_max = 2600, prev_max = 2600.
    Vec<MdSyncPoint> pts = {};
    md_sync_begin(&pts);
    md_sync_add(&pts, 1000.0f, 2200.0f);
    md_sync_finish(&pts, 3000.0f, 3200.0f, 3000.0f, 3200.0f);

    const f32 view_h = 600.0f;
    const f32 raw_max = 2600.0f;
    const f32 prev_max = 2600.0f;

    // Top aligns to top, bottom aligns to bottom.
    CHECK(nearf(md_sync_scroll_raw_to_preview(pts.data, pts.count, 0.0f, raw_max, prev_max, view_h), 0.0f, 0.01f));
    CHECK(nearf(md_sync_scroll_raw_to_preview(pts.data, pts.count, raw_max, raw_max, prev_max, view_h), prev_max, 0.01f));

    // When boundary (raw_y = 1000) is at the exact vertical center of the raw viewport (raw_scroll = 700, view_h = 600):
    // preview must place prev_y = 2200 at the exact vertical center of the preview viewport (prev_scroll = 1900)!
    // (Naive proportional sync would have put preview at 700 instead of 1900 — 1200 px off!)
    const f32 ps = md_sync_scroll_raw_to_preview(pts.data, pts.count, 700.0f, raw_max, prev_max, view_h);
    CHECKF(nearf(ps, 1900.0f, 0.5f), "expected 1900, got %.2f", ps);

    // Reverse sync: scrolling preview so prev_y = 2200 is at center (prev_scroll = 1900) puts raw_y = 1000 at center (raw_scroll = 700)!
    const f32 rs = md_sync_scroll_preview_to_raw(pts.data, pts.count, 1900.0f, prev_max, raw_max, view_h);
    CHECKF(nearf(rs, 700.0f, 0.5f), "expected 700, got %.2f", rs);

    // Monotonicity across the entire scroll range in both directions.
    f32 last_p = -1.0f, last_r = -1.0f;
    for (u32 i = 0; i <= 100; ++i) {
        const f32 s = raw_max * ((f32)i / 100.0f);
        const f32 p = md_sync_scroll_raw_to_preview(pts.data, pts.count, s, raw_max, prev_max, view_h);
        const f32 r = md_sync_scroll_preview_to_raw(pts.data, pts.count, s, prev_max, raw_max, view_h);
        CHECK(p >= last_p - 0.01f);
        CHECK(r >= last_r - 0.01f);
        last_p = p;
        last_r = r;
    }

    vec_free(&pts);
}

TEST(test_md_sync_short_and_empty, "md_sync: short docs, zero max scroll, and fallback without anchors") {
    // Short doc (max_scroll < view_h): anchor_frac ramps smoothly 0 -> 0.5 -> 1.
    CHECK(nearf(md_sync_anchor_frac(0.0f, 300.0f, 800.0f), 0.0f, 0.001f));
    CHECK(nearf(md_sync_anchor_frac(150.0f, 300.0f, 800.0f), 0.5f, 0.001f));
    CHECK(nearf(md_sync_anchor_frac(300.0f, 300.0f, 800.0f), 1.0f, 0.001f));

    // Zero scrollable height returns 0 safely.
    CHECK(md_sync_scroll_raw_to_preview(nullptr, 0, 100.0f, 500.0f, 0.0f, 600.0f) == 0.0f);
    CHECK(md_sync_scroll_preview_to_raw(nullptr, 0, 100.0f, 500.0f, 0.0f, 600.0f) == 0.0f);

    // Fallback proportional mapping when no anchor table exists.
    CHECK(nearf(md_sync_scroll_raw_to_preview(nullptr, 0, 250.0f, 500.0f, 1000.0f, 600.0f), 500.0f, 0.5f));
}
