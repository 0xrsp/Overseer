// Pure file-tree model, sorting, search matching, and size formatting (text/file_tree.h). No Win32.
#include "text/file_tree.h"
#include "zc/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ft_clear(FileTree* t) {
    t->nodes.count = 0;
    t->pool.count = 0;
    t->roots.count = 0;
    t->visible.count = 0;
}

void ft_free(FileTree* t) {
    vec_free(&t->nodes);
    vec_free(&t->pool);
    vec_free(&t->roots);
    vec_free(&t->visible);
}

const char* ft_str(const FileTree* t, u32 off) {
    if (!t || off >= t->pool.count) return "";
    return t->pool.data + off;
}

u32 ft_add_str(FileTree* t, const char* s) {
    if (!s) s = "";
    const u32 len = (u32)strlen(s);
    const u32 off = t->pool.count;
    if (!vec_append(&t->pool, s, len + 1)) return 0;
    return off;
}

u32 ft_add_node(FileTree* t, u32 parent, u8 root_idx, u32 depth, const char* name, const char* path, const char* rel,
                bool is_dir, bool is_link, u64 size, u64 mtime) {
    const u32 n_off = ft_add_str(t, name);
    const u32 p_off = ft_add_str(t, path);
    const u32 r_off = ft_add_str(t, rel);
    const u32 idx = t->nodes.count;
    FileTreeNode* node = vec_push(&t->nodes);
    if (!node) return FT_NONE;
    *node = {};
    node->name_off = n_off;
    node->path_off = p_off;
    node->rel_off = r_off;
    node->parent = parent;
    node->first_child = FT_NONE;
    node->depth = depth;
    node->size = size;
    node->mtime = mtime;
    node->root_idx = root_idx;
    node->is_dir = is_dir;
    node->is_link = is_link;
    return idx;
}

static char low_ascii(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static int cmp_names_ci(const char* a, const char* b) {
    const char* pa = a;
    const char* pb = b;
    while (*pa && *pb) {
        const char ca = low_ascii(*pa), cb = low_ascii(*pb);
        if (ca != cb) return (u8)ca < (u8)cb ? -1 : 1;
        ++pa;
        ++pb;
    }
    if (*pa != *pb) return *pa ? 1 : -1;
    return strcmp(a, b);
}

static const FileTree* s_sort_tree;

static int cmp_nodes(const void* pa, const void* pb) {
    const FileTreeNode* a = (const FileTreeNode*)pa;
    const FileTreeNode* b = (const FileTreeNode*)pb;
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    return cmp_names_ci(ft_str(s_sort_tree, a->name_off), ft_str(s_sort_tree, b->name_off));
}

void ft_sort_range(FileTree* t, u32 first, u32 count) {
    if (!t || count < 2 || first + count > t->nodes.count) return;
    s_sort_tree = t;
    qsort(t->nodes.data + first, count, sizeof(FileTreeNode), cmp_nodes);
    s_sort_tree = nullptr;
}

static void push_visible_subtree(FileTree* t, u32 idx) {
    if (idx >= t->nodes.count) return;
    vec_push(&t->visible, idx);
    const FileTreeNode* n = &t->nodes.data[idx];
    if (!n->is_dir || !n->expanded || !n->loaded || n->first_child == FT_NONE) return;
    const u32 first = n->first_child;
    const u32 count = n->child_count;
    for (u32 i = 0; i < count; ++i) push_visible_subtree(t, first + i);
}

void ft_rebuild_visible(FileTree* t) {
    t->visible.count = 0;
    for (u32 i = 0; i < t->roots.count; ++i) push_visible_subtree(t, t->roots.data[i]);
}

bool ft_search_skip_dir(const char* name) {
    if (!name || !name[0]) return false;
    return str_ieq(name, ".git") || str_ieq(name, "node_modules") || str_ieq(name, ".overseer") ||
           str_ieq(name, ".vs") || str_ieq(name, "__pycache__");
}

bool ft_is_dim_entry(const char* name) {
    return ft_search_skip_dir(name);
}

static const char* find_ci(const char* hay, const char* needle, u32 needle_len) {
    if (!needle_len) return hay;
    for (const char* p = hay; *p; ++p) {
        u32 i = 0;
        while (i < needle_len && p[i] && low_ascii(p[i]) == low_ascii(needle[i])) ++i;
        if (i == needle_len) return p;
    }
    return nullptr;
}

i32 ft_score_match(const char* rel, const char* name, const char* query) {
    if (!query || !query[0]) return 0;
    if (!rel) rel = "";
    if (!name) name = "";
    const char* p = query;
    i32 score = 0;
    u32 tokens = 0;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        const char* start = p;
        while (*p && *p != ' ' && *p != '\t') ++p;
        const u32 tlen = (u32)(p - start);
        ++tokens;
        const char* hit_name = find_ci(name, start, tlen);
        const char* hit_rel = find_ci(rel, start, tlen);
        if (!hit_name && !hit_rel) return -1;
        if (hit_name) {
            if (hit_name == name && name[tlen] == 0) score += 200;
            else if (hit_name == name) score += 120;
            else score += 60;
        } else {
            score += 20;
        }
    }
    if (!tokens) return 0;
    const u32 rlen = (u32)strlen(rel);
    const i32 len_bonus = rlen < 200 ? (i32)(200 - rlen) / 4 : 0;
    return score + len_bonus;
}

void ft_format_size(u64 bytes, char* out, u32 cap) {
    if (!cap) return;
    if (bytes < 1024) snprintf(out, cap, "%llu B", (unsigned long long)bytes);
    else if (bytes < 1024ull * 1024) snprintf(out, cap, "%.1f KB", (double)bytes / 1024.0);
    else if (bytes < 1024ull * 1024 * 1024) snprintf(out, cap, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else snprintf(out, cap, "%.1f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
}
