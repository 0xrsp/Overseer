// Unit tests for pure file-tree model, sorting, search scoring, and size formatting (text/file_tree.h).
#include "text/file_tree.h"
#include "test.h"
#include <string.h>

TEST(test_file_tree_sort_and_visible, "file_tree: sort order and expand/collapse visibility") {
    FileTree t = {};
    const u32 f1 = ft_add_node(&t, FT_NONE, 0, 0, "zeta.txt", "C:\\p\\zeta.txt", "zeta.txt", false, false, 10, 0);
    const u32 d1 = ft_add_node(&t, FT_NONE, 0, 0, "src", "C:\\p\\src", "src", true, false, 0, 0);
    const u32 f2 = ft_add_node(&t, FT_NONE, 0, 0, "Alpha.md", "C:\\p\\Alpha.md", "Alpha.md", false, false, 20, 0);
    const u32 d2 = ft_add_node(&t, FT_NONE, 0, 0, "Docs", "C:\\p\\Docs", "Docs", true, false, 0, 0);
    CHECK(f1 != FT_NONE && d1 != FT_NONE && f2 != FT_NONE && d2 != FT_NONE);

    ft_sort_range(&t, 0, 4);
    for (u32 i = 0; i < 4; ++i) vec_push(&t.roots, i);

    // Dirs first (Docs, src), then files (Alpha.md, zeta.txt).
    CHECK(!strcmp(ft_str(&t, t.nodes.data[0].name_off), "Docs"));
    CHECK(!strcmp(ft_str(&t, t.nodes.data[1].name_off), "src"));
    CHECK(!strcmp(ft_str(&t, t.nodes.data[2].name_off), "Alpha.md"));
    CHECK(!strcmp(ft_str(&t, t.nodes.data[3].name_off), "zeta.txt"));

    // Add children to src (index 1).
    const u32 c_first = t.nodes.count;
    ft_add_node(&t, 1, 0, 1, "main.cpp", "C:\\p\\src\\main.cpp", "src/main.cpp", false, false, 100, 0);
    ft_add_node(&t, 1, 0, 1, "app", "C:\\p\\src\\app", "src/app", true, false, 0, 0);
    ft_sort_range(&t, c_first, 2);
    t.nodes.data[1].first_child = c_first;
    t.nodes.data[1].child_count = 2;
    t.nodes.data[1].loaded = true;

    // Collapsed: only the 4 top-level nodes are visible.
    ft_rebuild_visible(&t);
    CHECK(t.visible.count == 4);

    // Expanded src: Docs, src, app, main.cpp, Alpha.md, zeta.txt.
    t.nodes.data[1].expanded = true;
    ft_rebuild_visible(&t);
    CHECK(t.visible.count == 6);
    CHECK(!strcmp(ft_str(&t, t.nodes.data[t.visible.data[2]].name_off), "app"));
    CHECK(!strcmp(ft_str(&t, t.nodes.data[t.visible.data[3]].name_off), "main.cpp"));

    ft_free(&t);
}

TEST(test_file_tree_search_score, "file_tree: multi-token search scoring and skip dirs") {
    CHECK(ft_search_skip_dir(".git"));
    CHECK(ft_search_skip_dir("node_modules"));
    CHECK(ft_search_skip_dir(".overseer"));
    CHECK(!ft_search_skip_dir("src"));
    CHECK(!ft_search_skip_dir(".github"));

    CHECK(ft_score_match("src/app/files_panel.cpp", "files_panel.cpp", "files") >
          ft_score_match("src/files/other.cpp", "other.cpp", "files"));
    CHECK(ft_score_match("src/app/shell.cpp", "shell.cpp", "app shell") >= 0);
    CHECK(ft_score_match("src/app/shell.cpp", "shell.cpp", "app missing") < 0);
    CHECK(ft_score_match("README.md", "README.md", "README.md") >
          ft_score_match("docs/README.md.bak", "README.md.bak", "README.md"));
}

TEST(test_file_tree_format_size, "file_tree: size formatting") {
    char buf[32];
    ft_format_size(0, buf, sizeof(buf));
    CHECK(!strcmp(buf, "0 B"));
    ft_format_size(512, buf, sizeof(buf));
    CHECK(!strcmp(buf, "512 B"));
    ft_format_size(1536, buf, sizeof(buf));
    CHECK(!strcmp(buf, "1.5 KB"));
    ft_format_size(2ull * 1024 * 1024, buf, sizeof(buf));
    CHECK(!strcmp(buf, "2.0 MB"));
}
