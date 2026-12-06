#pragma once
// Pure file-tree model, sorting, search matching, and size formatting for the Files sidebar panel (no Win32).
#include "zc/vec.h"

constexpr u32 FT_NONE = 0xFFFFFFFFu;

struct FileTreeNode {
    u32 name_off;
    u32 path_off;
    u32 rel_off;        // root-relative path with '/' separators ("." for root node itself)
    u32 parent;         // FT_NONE for top-level entries
    u32 first_child;    // FT_NONE until loaded or if empty
    u32 child_count;
    u32 depth;
    u64 size;
    u64 mtime;          // FILETIME ticks
    u8 root_idx;
    bool is_dir;
    bool is_link;
    bool loaded;
    bool expanded;
};

struct FileTree {
    Vec<FileTreeNode> nodes;
    Vec<char> pool;     // NUL-terminated UTF-8 strings
    Vec<u32> roots;     // top-level node indices
    Vec<u32> visible;   // flattened node indices in display order
};

void ft_clear(FileTree* t);
void ft_free(FileTree* t);

const char* ft_str(const FileTree* t, u32 off);
u32 ft_add_str(FileTree* t, const char* s);

// Appends a node to `t->nodes`. Returns FT_NONE on OOM.
u32 ft_add_node(FileTree* t, u32 parent, u8 root_idx, u32 depth, const char* name, const char* path, const char* rel,
                bool is_dir, bool is_link, u64 size, u64 mtime);

// Sorts a contiguous slice of sibling nodes [first, first + count) before any children of those nodes are added:
// directories first, then files, case-insensitive ASCII alphabetical with exact byte tie-breaker.
void ft_sort_range(FileTree* t, u32 first, u32 count);

// Rebuilds `t->visible` in depth-first pre-order across `t->roots` and expanded directory children.
void ft_rebuild_visible(FileTree* t);

// True for heavy / generated directories skipped during recursive search walks (never skipped when user expands).
bool ft_search_skip_dir(const char* name);

// True for entries drawn slightly dimmed in the tree (.git, node_modules, .overseer, __pycache__, .vs).
bool ft_is_dim_entry(const char* name);

// Multi-token case-insensitive match of `query` against `rel` / `name`. Returns -1 if no match, else >= 0 score
// (higher = stronger match: exact basename > basename prefix > basename substring > path match).
i32 ft_score_match(const char* rel, const char* name, const char* query);

// Formats byte count compactly ("12 B", "1.4 KB", "3.2 MB", "1.1 GB").
void ft_format_size(u64 bytes, char* out, u32 cap);
