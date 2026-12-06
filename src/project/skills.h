#pragma once
// Agent Skills (DESIGN.md §10): a skill is a folder holding SKILL.md (YAML frontmatter with `name` and `description`,
// then the instructions) plus any other files it refers to.
//
// Skill folders, scanned in this order; a later folder replaces a same-named skill from an earlier one, so the more
// specific scope wins (project > user > bundled; within a scope the app's own folder wins):
//   bundled   <exe dir>\skills
//   user      %USERPROFILE%\.agents\skills, %USERPROFILE%\.claude\skills, <config dir>\skills
//   project   per root (extra roots first, the main root last): .agents\skills, .claude\skills, .ade\skills
// Every folder is read only one level deep (<folder>\<skill>\SKILL.md). Untrusted input: at most SKILL_MAX skills,
// frontmatter only within the first SKILL_FRONTMATTER_MAX bytes, names / descriptions bounded.
#include "zc/vec.h"

constexpr u32 SKILL_MAX = 200;
constexpr u32 SKILL_NAME_CAP = 65;              // spec: name <= 64 chars
constexpr u32 SKILL_DESC_CAP = 1025;            // spec: description <= 1024 chars
constexpr u32 SKILL_PATH_CAP = 1024;
constexpr u32 SKILL_FRONTMATTER_MAX = 8 * 1024;
constexpr u32 SKILL_FILE_MAX = 512 * 1024;      // SKILL.md / skill files returned by the skill tool

enum SkillScope : u8 { SKILL_BUNDLED, SKILL_USER, SKILL_PROJECT };

struct Skill {
    char name[SKILL_NAME_CAP];
    char description[SKILL_DESC_CAP];
    char dir[SKILL_PATH_CAP];       // absolute folder (backslashes)
    u8 scope;                       // SkillScope
};

struct SkillList {
    Vec<Skill> items;               // sorted by name (deterministic prompt text)
};

// Where to look besides the project roots. Null fields = the defaults above; "" = skip that source.
struct SkillSources {
    const char* bundled_dir;        // <exe dir>\skills
    const char* user_dir;           // <config dir>\skills
    const char* home_dir;           // %USERPROFILE% (its .agents\skills and .claude\skills)
};
// Process-wide override of the defaults (tests, scratch runs). Null restores the defaults. Call before any scan.
void skills_set_sources(const SkillSources* src);

// ---- frontmatter (pure) ----

struct SkillMeta {
    char name[SKILL_NAME_CAP];
    char description[SKILL_DESC_CAP];
    u32 body_offset;                // first byte after the closing '---' line (0 when there is no frontmatter)
};
// Parses a leading `---` ... `---` block: `key: value` lines, single / double quoted values, block scalars `|` / `>`
// (with -/+ chomping indicators accepted), other keys and nested maps ignored. Values are trimmed and capped. False
// when there is no (closed) frontmatter within SKILL_FRONTMATTER_MAX bytes.
bool skill_parse_frontmatter(const char* text, u32 len, SkillMeta* out);
// Valid skill name: 1..64 chars of [a-z0-9-] (upper case and '_' tolerated), no leading / trailing '-'.
bool skill_name_ok(const char* name);

// ---- discovery ----

// Scans every source (see the order above) for `roots` (normalized absolute folders, roots[0] = main root).
// Replaces the list's contents. Skills without a valid name or a description are skipped.
void skills_scan(const char* const* roots, u32 root_count, SkillList* out);
// Scans only Overseer's own skill folders (bundled `<exe>\skills`, `<config>\skills`, and per-root `.ade\skills`),
// skipping `.claude` / `.agents` folders that harness agents scan themselves.
void skills_scan_ade(const char* const* roots, u32 root_count, SkillList* out);
// Scans one skills folder into the list (same-named skills are replaced); used by skills_scan.
void skills_scan_dir(SkillList* list, const char* dir, u8 scope);
void skills_free(SkillList* list);
const Skill* skill_find(const SkillList* list, const char* name);       // ASCII case-insensitive

// Prompt section (DESIGN §7 step 3): one line per skill "- name: description" (`with_paths`: "- name (<dir>/SKILL.md):
// description", forward slashes, for harness agents without the `skill` tool), truncated at 160 B, capped at
// `max_bytes` (0 = 8 KB) with a note naming how many were left out. Empty list → nothing appended.
void skills_index_text(const SkillList* list, Vec<char>* out, u32 max_bytes = 0, bool with_paths = false);
