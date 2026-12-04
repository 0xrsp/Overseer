// Session list cache for the Projects panel (app/projects_panel.h): session_list reads only the first line of each
// session file, still too much for every frame, so lists are kept per project and re-read after a few seconds or
// when an action changed them.
#include "app/projects_panel.h"
#include "core/str.h"
#include "core/timer.h"
#include "project/projects.h"
#include <string.h>

namespace {
struct ProjSessions {
    char project[PROJECT_ID_LEN];
    Vec<SessionHeader> list;
    f64 loaded_at;          // 0 = stale
};
}  // namespace

static Vec<ProjSessions> s_cache;
static constexpr f64 REFRESH_S = 4.0;

const Vec<SessionHeader>* prj_sessions(const char* project_id) {
    ProjSessions* e = nullptr;
    for (u32 i = 0; i < s_cache.count && !e; ++i)
        if (!strcmp(s_cache.data[i].project, project_id)) e = &s_cache.data[i];
    if (!e) {
        e = vec_push(&s_cache);
        if (!e) return nullptr;
        str_copy(e->project, sizeof(e->project), project_id);
    }
    const f64 now = timer_now();
    if (e->loaded_at == 0.0 || now - e->loaded_at > REFRESH_S) {
        e->list.count = 0;
        session_list(project_id, &e->list);
        e->loaded_at = now;
    }
    return &e->list;
}

void prj_sessions_invalidate(const char* project_id) {
    for (u32 i = 0; i < s_cache.count; ++i)
        if (!project_id || !strcmp(s_cache.data[i].project, project_id)) s_cache.data[i].loaded_at = 0.0;
}
