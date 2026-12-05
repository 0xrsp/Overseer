// ade project tools: project_list, project_create, project_update.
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
      "Change a project: name, saved instructions (sent to every chat in it), the account / model / effort / mode new "
      "chats start with, extra folders. A default mode above yours and adding folders need the user (or full mode).",
      "{\"type\":\"object\",\"properties\":{\"project\":{\"type\":\"string\",\"minLength\":1},"
      "\"name\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":120},"
      "\"instructions\":{\"type\":\"string\",\"maxLength\":8000,\"description\":\"Replaces the saved instructions (\\\"\\\" clears)\"},"
      "\"default_account\":{\"type\":\"string\",\"description\":\"Account id or label; \\\"\\\" = the global default\"},"
      "\"default_model\":{\"type\":\"string\",\"description\":\"\\\"\\\" = follow the account\"},"
      "\"default_effort\":{\"type\":\"string\",\"enum\":[\"default\",\"none\",\"minimal\",\"low\",\"medium\",\"high\",\"xhigh\",\"max\"]},"
      "\"default_mode\":{\"type\":\"string\",\"enum\":[\"default\",\"plan\",\"ask\",\"auto-edit\",\"full\"],\"description\":\"default = the global default\"},"
      "\"add_folders\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"maxItems\":8}},"
      "\"required\":[\"project\"],\"additionalProperties\":false}",
      project_update, 0 },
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

static void update_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    Project* p = projects_find(&g_projects, ade_str(r, "project"));
    if (!p) {
        if (chats_is(ade_str(r, "project"))) ade_errorf(r, "\"chats\" has no settings of its own (settings_set changes the global defaults).");
        else ade_errorf(r, "There is no project %s (project_list shows them).", ade_str(r, "project"));
        return;
    }
    // Who may change what: the caller must be able to run chats in this project at its default mode (instructions
    // and defaults steer every chat there), and folders widen what those chats reach (full mode only).
    u8 cur_mode = PERM_ASK;
    perm_mode_parse(p->default_mode[0] ? p->default_mode : g_config.default_mode, &cur_mode);
    AdeScope scope;
    ade_scope_of(p->id, cur_mode, &scope);
    char why[256];
    if (!delegate_allowed(&c.scope.d, &scope.d, why, sizeof(why))) {
        ade_errorf(r, "Not allowed: chats in this project run in mode %s, so changing it needs that much: %s. Ask the user.",
                   perm_mode_name(cur_mode), why);
        return;
    }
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
    // Saved instructions reach every later chat there, also ones the user runs in full mode: only callers whose own
    // folders cover the project's (or in full mode) may rewrite them.
    if (ade_has(r, "instructions") && c.scope.d.mode != PERM_FULL && !delegate_covers(&c.scope.d, &scope.d)) {
        ade_errorf(r, "Not allowed: this project's folders are outside your session's, so its saved instructions need full mode to change. Ask the user.");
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
    char roots[PROJECT_ROOTS_MAX][512];
    u32 nroots = 0;
    if (adding) {
        for (u32 k = json_node(r->a, add)->first; k != JSON_NONE; k = json_node(r->a, k)->next) {
            if (nroots == PROJECT_ROOTS_MAX || p->root_count + nroots >= PROJECT_ROOTS_MAX) {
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
    for (u32 i = 0; i < nroots; ++i)
        if (project_add_root(p, roots[i])) ade_printf(r, "Added folder %s\n", roots[i]);
    state_projects_changed();
    if (!r->text.count) ade_printf(r, "Nothing to change.");
}

static void project_update(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, update_ui);
    ade_finish(&r, out);
}
