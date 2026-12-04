// System prompt: built once per session (project/prompt.h) and frozen (prompt caching; newer Claude models reject
// old thinking blocks after a system change). Later instruction edits reach the model as a note in the next user
// message.
#include "agent/loop_files.h"
#include "agent/loop_internal.h"
#include "core/json.h"
#include "llm/models.h"
#include "project/prompt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char* cstr(const Vec<char>* v) { return v->data ? v->data : ""; }

static void set_text(Vec<char>* v, const char* s) {
    v->count = 0;
    buf_append(v, s, (u32)strlen(s));
}

void loop_prompt_prepare(AgentSession* s, const TurnCopy* ctx, Vec<char>* note) {
    const char* roots[17];
    u32 nroots = 0;
    roots[nroots++] = ctx->root;
    for (u32 i = 0; i < ctx->extra_root_count && nroots < ARRAY_COUNT(roots); ++i) roots[nroots++] = ctx->extra_roots[i];

    char shell[1100], model_desc[200];
    if (ctx->bash_path && ctx->bash_path[0]) snprintf(shell, sizeof(shell), "Git Bash (%s)", ctx->bash_path);
    else snprintf(shell, sizeof(shell), "cmd.exe (Git Bash not found)");
    AcquireSRWLockShared(&s->lock);
    char model[96];
    snprintf(model, sizeof(model), "%s", s->settings.model[0] ? s->settings.model : ctx->account.model);
    ReleaseSRWLockShared(&s->lock);
    const ModelCaps* caps = model_find(ctx->account.provider, model);
    snprintf(model_desc, sizeof(model_desc), "%s (%s)", caps ? caps->name : model, provider_id(ctx->account.provider));

    PromptInputs in = {};
    in.roots = roots;
    in.root_count = nroots;
    in.shell_desc = shell;
    in.bin_dir = ctx->bin_dir;
    in.global_instructions = ctx->global_instructions;
    in.project_instructions = ctx->project_instructions;
    in.read_agents_md = ctx->read_agents_md;
    in.read_claude_md = ctx->read_claude_md;
    in.read_gemini_md = ctx->read_gemini_md;
    in.preamble_override = ctx->preamble_override;
    in.model_desc = model_desc;
    in.use_worktrees = ctx->use_worktrees;

    Vec<char> cached = {}, rest = {};
    prompt_build(&in, &cached, &rest);
    if (!s->prompt_ready) {
        s->prompt_ready = true;
        if (loop_prompt_load(s->header.id, &s->sys_cached, &s->sys_rest)) {
            set_text(&s->seen_rest, cstr(&s->sys_rest));
        } else {
            set_text(&s->sys_cached, cstr(&cached));
            set_text(&s->sys_rest, cstr(&rest));
            set_text(&s->seen_rest, cstr(&rest));
            loop_prompt_save(s->header.id, cstr(&s->sys_cached), cstr(&s->sys_rest));
        }
    }
    if (strcmp(cstr(&rest), cstr(&s->seen_rest)) != 0) {
        prompt_instructions_changed_note(&in, note);
        set_text(&s->seen_rest, cstr(&rest));
    }
    vec_free(&cached);
    vec_free(&rest);
}
