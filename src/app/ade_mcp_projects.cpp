// ade project tools: project_list, project_create, project_update, project_remove.
#include "agent/fsutil.h"
#include "agent/glob.h"
#include "app/ade_mcp_internal.h"
#include "app/projects_panel.h"
#include "app/state.h"
#include "zc/str.h"
#include "project/chats.h"
#include <stdio.h>
#include <string.h>

static void project_list(void*, const JsonDoc*, u32, McpToolResult*);
static void project_create(void*, const JsonDoc*, u32, McpToolResult*);
static void project_update(void*, const JsonDoc*, u32, McpToolResult*);
static void project_remove(void*, const JsonDoc*, u32, McpToolResult*);

static const McpToolDef TOOLS[] = {
    { "project_list",
      "List the app's projects: id, name, folders, the defaults new chats in it start with, and how much of its "
      "saved instructions there are. \"chats\" is the pseudo-project of chats without a folder.",
      "{\"type\":\"object\",\"properties\":{\"instructions\":{\"type\":\"boolean\",\"description\":\"Include each project's saved instructions text\"}},"
      "\"additionalProperties\":false}",
      project_list, MCP_TOOL_READONLY },
    { "project_create",
      "Add an existing folder as a project (nothing in the folder changes). Returns its id for chat_new.",
      "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"minLength\":1,\"description\":\"Absolute folder path\"},"
      "\"name\":{\"type\":\"string\",\"maxLength\":120}},\"required\":[\"path\"],\"additionalProperties\":false}",
      project_create, 0 },
    { "project_update",
      "Change a project: name, saved instructions and instructions file (sent to every chat in it), the account / model "
      "/ effort / mode new chats start with, extra folders, worktrees. A default mode above yours, adding or removing "
      "folders and turning worktrees off need the user (or full mode).",
      "{\"type\":\"object\",\"properties\":{\"project\":{\"type\":\"string\",\"minLength\":1},"
      "\"name\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":120},"
      "\"instructions\":{\"type\":\"string\",\"maxLength\":8000,\"description\":\"Replaces the saved instructions (\\\"\\\" clears)\"},"
      "\"instructions_file\":{\"type\":\"string\",\"maxLength\":500,\"description\":\"File with more saved instructions: absolute "
      "or relative to the main folder, inside your folders and the project's unless full mode (\\\"\\\" clears)\"},"
      "\"default_account\":{\"type\":\"string\",\"description\":\"Account id or label; \\\"\\\" = the global default\"},"
      "\"default_model\":{\"type\":\"string\",\"description\":\"\\\"\\\" = follow the account\"},"
      "\"default_effort\":{\"type\":\"string\",\"enum\":[\"default\",\"none\",\"minimal\",\"low\",\"medium\",\"high\",\"xhigh\",\"max\"]},"
      "\"default_mode\":{\"type\":\"string\",\"enum\":[\"default\",\"plan\",\"ask\",\"auto-edit\",\"full\"],\"description\":\"default = the global default\"},"
      "\"add_folders\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"maxItems\":8},"
      "\"remove_folders\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"maxItems\":8,\"description\":\"Extra folders to drop "
      "from the project (not the main one; nothing on disk changes)\"},"
      "\"worktrees\":{\"type\":\"boolean\",\"description\":\"Agents make code changes in a git worktree of their own instead of "
      "the checkout (also needs settings_set worktrees on)\"}},"
      "\"required\":[\"project\"],\"additionalProperties\":false}",
      project_update, 0 },
    { "project_remove",
      "Remove a project from the app's list and close its open tabs. Its files and saved chats stay on disk (project_create "
      "on the folder brings the chats back), but its settings (saved instructions, defaults, extra folders) are gone. Not "
      "your own project, nor one with a chat running; needs your folders to cover the project's (or full mode).",
      "{\"type\":\"object\",\"properties\":{\"project\":{\"type\":\"string\",\"minLength\":1}},"
      "\"required\":[\"project\"],\"additionalProperties\":false}",
      project_remove, 0 },
};

ADE_MCP_TOOLS(projects, TOOLS, 0, nullptr)

// ---- project_list -----------------------------------------------------------------------------------------

static void list_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    const bool instr = ade_bool(r, "instructions", false);
    ade_printf(r, "- chats \"Chats\": chats without a project, each in its own scratch folder%s\n",
               c.s && chats_is(c.project) ? " (your chat is here)" : "");
    for (u32 i = 0; i < g_projects.rows.count; ++i) {
        const Project* p = &g_projects.rows.data[i];
        ade_printf(r, "- %s \"%s\"%s\n  folders:", p->id, p->name, c.s && !strcmp(c.project, p->id) ? " (your project)" : "");
        for (u32 k = 0; k < p->root_count; ++k) ade_printf(r, " %s%s", p->roots[k], k + 1 < p->root_count ? ";" : "");
        const Account* a = acct_find((const AcctTable*)&g_accounts, p->default_account);
        ade_printf(r, "\n  new chats: account %s / model %s / effort %s / mode %s\n", a ? a->label : "(global default)",
                   p->default_model[0] ? p->default_model : "(account's)", effort_id(p->default_effort),
                   p->default_mode[0] ? p->default_mode : "(global default)");
        const u32 n = (u32)strlen(p->instructions);
        if (p->instructions_file[0]) ade_printf(r, "  instructions file: %s\n", p->instructions_file);
        if (p->flags & PRJ_NO_WORKTREES) ade_printf(r, "  worktrees: off (agents change the checkout itself)\n");
        // Another project's instructions are its own (they may name internals): only for callers that reach it.
        AdeScope ps;
        const bool reach = c.scope.d.mode == PERM_FULL || (c.s && !strcmp(c.project, p->id)) ||
                           (ade_scope_of(p->id, PERM_PLAN, &ps) && delegate_covers(&c.scope.d, &ps.d));
        if (!instr || !reach) {
            ade_printf(r, "  saved instructions: %u characters%s\n", n, instr && n ? " (not shown: outside your session's folders)" : "");
        } else if (n) {
            ade_printf(r, "  saved instructions:\n");
            ade_append(r, p->instructions, n);
            ade_printf(r, "\n");
        }
    }
}

static void project_list(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, list_ui);
    ade_finish(&r, out);
}

// A local folder an agent may name: normalized, not a UNC / device path (merely checking that a \\host\share
// folder exists sends the user's NTLM credentials to that host), and existing.
static bool agent_folder(const char* in, char* out, u32 cap) {
    if (!project_normalize_path(in, out, cap)) return false;
    if ((out[0] == '\\' || out[0] == '/') && (out[1] == '\\' || out[1] == '/')) return false;
    return path_is_dir(out);
}

// ---- project_create ---------------------------------------------------------------------------------------

static void create_ui(AdeReq* r) {
    char path[512];
    if (!agent_folder(ade_str(r, "path"), path, sizeof(path))) {
        ade_errorf(r, "\"%s\" is not an existing local folder (give an absolute path).", ade_str(r, "path"));
        return;
    }
    // A project's chats read its folder without asking: an agent may only make one of a folder it reaches itself.
    AdeCaller c;
    ade_caller(r, &c);
    const char* const target_roots[] = { path };
    DelegateScope target = {};
    target.mode = PERM_PLAN;
    target.roots = target_roots;
    target.root_count = 1;
    if (c.scope.d.mode != PERM_FULL && !delegate_covers(&c.scope.d, &target)) {
        ade_errorf(r, "Not allowed: %s is outside your session's folders, so making it a project needs full mode. Ask the user.", path);
        return;
    }
    char id[PROJECT_ID_LEN];
    project_id_for_path(path, id);
    if (Project* p = projects_find(&g_projects, id)) {
        ade_printf(r, "That folder is already the project %s \"%s\".", p->id, p->name);
        return;
    }
    Project* p = projects_add(&g_projects, path, ade_str(r, "name"));
    if (!p) {
        ade_errorf(r, "Couldn't add the project.");
        return;
    }
    p->last_used_ms = tr_now_ms();
    state_projects_changed();
    prj_sessions_invalidate(p->id);
    ade_printf(r, "Created project %s \"%s\" for %s.", p->id, p->name, p->roots[0]);
}

static void project_create(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, create_ui);
    ade_finish(&r, out);
}

// ---- project_update ---------------------------------------------------------------------------------------

// The project named by "project" when the caller may manage it: it must be able to run chats there at the
// project's default mode (instructions and defaults steer every chat there). Null (error set) otherwise; `scope` gets
// the project's folders at that mode.
static Project* managed_project(AdeReq* r, const AdeCaller* c, const char* verb, AdeScope* scope, u8* cur_mode) {
    Project* p = projects_find(&g_projects, ade_str(r, "project"));
    if (!p) {
        if (chats_is(ade_str(r, "project")))
            ade_errorf(r, "\"chats\" is not a project: it can't be %s%s.", verb, strcmp(verb, "changed") ? "" : " (settings_set changes the global defaults)");
        else ade_errorf(r, "There is no project %s (project_list shows them).", ade_str(r, "project"));
        return nullptr;
    }
    *cur_mode = PERM_ASK;
    perm_mode_parse(p->default_mode[0] ? p->default_mode : g_config.default_mode, cur_mode);
    ade_scope_of(p->id, *cur_mode, scope);
    char why[256];
    if (!delegate_allowed(&c->scope.d, &scope->d, why, sizeof(why))) {
        ade_errorf(r, "Not allowed: chats in this project run in mode %s, so it can be %s only with that much: %s. Ask the user.",
                   perm_mode_name(*cur_mode), verb, why);
        return nullptr;
    }
    return p;
}

// `path` (normalized) is inside one of the scope's folders, also with links followed.
static bool inside_real(const DelegateScope* s, const char* path) {
    char real[1024];
    for (u32 i = 0; i < s->root_count; ++i)
        if (path_inside(path, s->roots[i]) && fs_confine(s->roots[i], path, real, sizeof(real))) return true;
    return false;
}

static void update_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    // Who may change what: managed_project's check for everything; folders widen what the project's chats reach
    // and worktrees off lets them edit the checkout itself (full mode only).
    u8 cur_mode;
    AdeScope scope;
    Project* p = managed_project(r, &c, "changed", &scope, &cur_mode);
    if (!p) return;
    char why[256];
    // "default" (or "") follows the global default. No "" in the schema's enum: Gemini rejects empty enum values.
    u8 mode = cur_mode;
    const bool set_mode = ade_has(r, "default_mode");
    const char* mode_arg = ade_str(r, "default_mode");
    const bool mode_global = !mode_arg[0] || !strcmp(mode_arg, "default");
    if (set_mode && !mode_global && !perm_mode_parse(mode_arg, &mode)) {
        ade_errorf(r, "Unknown mode \"%s\".", mode_arg);
        return;
    }
    if (set_mode && mode_global) perm_mode_parse(g_config.default_mode, &mode);
    scope.d.mode = mode;
    if (set_mode && !delegate_allowed(&c.scope.d, &scope.d, why, sizeof(why))) {
        ade_errorf(r, "Not allowed: %s. Ask the user to change the project's mode.", why);
        return;
    }
    const u32 add = json_get(r->a, r->o, "add_folders");
    const bool adding = json_kind(r->a, add) == JSON_ARRAY && json_node(r->a, add)->count;
    if (adding && c.scope.d.mode != PERM_FULL) {
        ade_errorf(r, "Not allowed: adding folders widens what this project's chats can reach; that needs full mode. Ask the user.");
        return;
    }
    // Removing one can make the caller's folders cover the project (its chats readable, its instructions writable).
    const u32 rem = json_get(r->a, r->o, "remove_folders");
    if (json_kind(r->a, rem) == JSON_ARRAY && json_node(r->a, rem)->count && c.scope.d.mode != PERM_FULL) {
        ade_errorf(r, "Not allowed: removing folders changes who reaches this project's chats; that needs full mode. Ask the user.");
        return;
    }
    // Saved instructions reach every later chat there, also ones the user runs in full mode: only callers whose own
    // folders cover the project's (or in full mode) may rewrite them.
    if (ade_has(r, "instructions") && c.scope.d.mode != PERM_FULL && !delegate_covers(&c.scope.d, &scope.d)) {
        ade_errorf(r, "Not allowed: this project's folders are outside your session's, so its saved instructions need full mode to change. Ask the user.");
        return;
    }
    // The instructions file's text goes into every chat's prompt like saved instructions: the same rule as those for
    // setting or clearing it, and the file must be one the caller reads anyway and part of the project (or full
    // mode). Stored resolved, so what was checked is what's read.
    const bool set_file = ade_has(r, "instructions_file");
    const char* file_in = ade_str(r, "instructions_file");
    char file[sizeof(p->instructions_file)] = "";
    if (set_file && c.scope.d.mode != PERM_FULL && !delegate_covers(&c.scope.d, &scope.d)) {
        ade_errorf(r, "Not allowed: this project's folders are outside your session's, so its instructions file needs full mode to change. Ask the user.");
        return;
    }
    if (set_file && file_in[0]) {
        if (!path_resolve(p->roots[0], file_in, file, sizeof(file)) || ((file[0] == '\\' || file[0] == '/') && (file[1] == '\\' || file[1] == '/'))) {
            ade_errorf(r, "\"%s\" is not a local file path (absolute, or relative to %s).", file_in, p->roots[0]);
            return;
        }
        if (c.scope.d.mode != PERM_FULL && !(inside_real(&c.scope.d, file) && inside_real(&scope.d, file))) {
            ade_errorf(r, "Not allowed: %s is not inside both your session's folders and the project's, so making it the instructions "
                          "file needs full mode. Ask the user.", file);
            return;
        }
    }
    const bool set_wt = ade_has(r, "worktrees");
    const bool wt = ade_bool(r, "worktrees", !(p->flags & PRJ_NO_WORKTREES));
    if (set_wt && !wt && !(p->flags & PRJ_NO_WORKTREES) && c.scope.d.mode != PERM_FULL) {
        ade_errorf(r, "Not allowed: with worktrees off agents edit the user's checkout directly; turning them off needs full mode. Ask the user.");
        return;
    }
    const Account* acct = nullptr;
    if (ade_str(r, "default_account")[0] && !(acct = ade_find_account(r, ade_str(r, "default_account")))) return;
    u8 effort = p->default_effort;
    if (ade_has(r, "default_effort")) {
        effort = effort_from_id(ade_str(r, "default_effort"));
        if (effort == EFF_DEFAULT && strcmp(ade_str(r, "default_effort"), "default")) {
            ade_errorf(r, "Unknown effort \"%s\".", ade_str(r, "default_effort"));
            return;
        }
    }
    // Folders to drop: extra ones only (the main folder is where chats start and instruction files are read).
    bool drop[PROJECT_ROOTS_MAX] = {};
    u32 ndrop = 0;
    if (json_kind(r->a, rem) == JSON_ARRAY) {
        for (u32 k = json_node(r->a, rem)->first; k != JSON_NONE; k = json_node(r->a, k)->next) {
            char norm[512];
            i32 at = -1;
            if (json_kind(r->a, k) == JSON_STRING && project_normalize_path(json_str(r->a, k), norm, sizeof(norm)))
                for (u32 i = 0; i < p->root_count && at < 0; ++i)
                    if (path_equal(p->roots[i], norm)) at = (i32)i;
            if (at == 0) {
                ade_errorf(r, "%s is the project's main folder; it can't be removed (project_remove drops the whole project).", p->roots[0]);
                return;
            }
            if (at < 0) {
                ade_errorf(r, "\"%s\" is not one of the project's folders (project_list shows them).", json_str(r->a, k));
                return;
            }
            if (!drop[at]) {
                drop[at] = true;
                ++ndrop;
            }
        }
    }
    char roots[PROJECT_ROOTS_MAX][512];
    u32 nroots = 0;
    if (adding) {
        for (u32 k = json_node(r->a, add)->first; k != JSON_NONE; k = json_node(r->a, k)->next) {
            if (nroots == PROJECT_ROOTS_MAX || p->root_count - ndrop + nroots >= PROJECT_ROOTS_MAX) {
                ade_errorf(r, "A project has at most %u folders.", PROJECT_ROOTS_MAX);
                return;
            }
            if (!agent_folder(json_str(r->a, k), roots[nroots], sizeof(roots[nroots]))) {
                ade_errorf(r, "\"%s\" is not an existing local folder.", json_str(r->a, k));
                return;
            }
            ++nroots;
        }
    }
    // Everything checked: apply.
    if (ade_has(r, "name")) {
        str_copy(p->name, sizeof(p->name), ade_str(r, "name"));
        ade_printf(r, "Name: %s\n", p->name);
    }
    if (ade_has(r, "instructions")) {
        str_copy(p->instructions, sizeof(p->instructions), ade_str(r, "instructions"));
        ade_printf(r, "Saved instructions: %u characters (new turns of its chats get them)\n", (u32)strlen(p->instructions));
    }
    if (ade_has(r, "default_account")) {
        p->default_account = acct ? acct->id : 0;
        ade_printf(r, "Default account: %s\n", acct ? acct->label : "(global default)");
    }
    if (ade_has(r, "default_model")) {
        str_copy(p->default_model, sizeof(p->default_model), ade_str(r, "default_model"));
        ade_printf(r, "Default model: %s\n", p->default_model[0] ? p->default_model : "(account's)");
    }
    if (ade_has(r, "default_effort")) {
        p->default_effort = effort;
        ade_printf(r, "Default effort: %s\n", effort_id(effort));
    }
    if (set_mode) {
        str_copy(p->default_mode, sizeof(p->default_mode), mode_global ? "" : perm_mode_name(mode));
        ade_printf(r, "Default mode: %s\n", p->default_mode[0] ? p->default_mode : "(global default)");
    }
    if (set_file) {
        str_copy(p->instructions_file, sizeof(p->instructions_file), file);
        ade_printf(r, "Instructions file: %s\n", file[0] ? file : "(none)");
    }
    if (set_wt) {
        p->flags = wt ? p->flags & ~(u32)PRJ_NO_WORKTREES : p->flags | PRJ_NO_WORKTREES;
        ade_printf(r, "Worktrees: %s%s\n", wt ? "on" : "off", wt && !g_config.worktrees ? " (but off for every project in the app's settings)" : "");
    }
    for (u32 i = p->root_count; i-- > 1;) {
        if (!drop[i]) continue;
        ade_printf(r, "Removed folder %s\n", p->roots[i]);
        memmove(p->roots[i], p->roots[i + 1], (p->root_count - i - 1) * sizeof(p->roots[0]));
        p->roots[--p->root_count][0] = 0;
    }
    for (u32 i = 0; i < nroots; ++i)
        if (project_add_root(p, roots[i])) ade_printf(r, "Added folder %s\n", roots[i]);
    state_projects_changed();
    if (!r->text.count) ade_printf(r, "Nothing to change.");
}

// ---- project_remove ---------------------------------------------------------------------------------------

static void remove_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    u8 cur_mode;
    AdeScope scope;
    Project* p = managed_project(r, &c, "removed", &scope, &cur_mode);
    if (!p) return;
    // Removing drops the project's settings (instructions, defaults, folders): only a caller that covers it.
    if (c.scope.d.mode != PERM_FULL && !delegate_covers(&c.scope.d, &scope.d)) {
        ade_errorf(r, "Not allowed: this project's folders are outside your session's, so removing it needs full mode. Ask the user.");
        return;
    }
    if (c.s && !strcmp(c.project, p->id)) {
        ade_errorf(r, "Not allowed: that is your own project (removing it would close your chat). Ask the user.");
        return;
    }
    // Removing closes the project's tabs; a running turn would be stopped, which is chat_stop's (or the user's) call.
    u32 tabs = 0;
    for (u32 i = 0; i < g_sessions.count; ++i) {
        if (strcmp(g_sessions.open[i].project, p->id)) continue;
        if (sess_busy(g_sessions.open[i].s)) {
            ade_errorf(r, "A chat in this project is running (%s/%s); stop it or let it finish first.", p->id, g_sessions.open[i].id);
            return;
        }
        ++tabs;
    }
    char id[PROJECT_ID_LEN], name[128], root[512];
    str_copy(id, sizeof(id), p->id);
    str_copy(name, sizeof(name), p->name);
    str_copy(root, sizeof(root), p->roots[0]);
    prj_remove_project(id);
    ade_printf(r, "Removed project %s \"%s\" from the list%s. %s and its saved chats stay on disk (project_create with that "
                  "folder brings them back); its settings are gone.", id, name, tabs ? ", closing its open tabs" : "", root);
}

static void project_remove(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, remove_ui);
    ade_finish(&r, out);
}

static void project_update(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, update_ui);
    ade_finish(&r, out);
}
