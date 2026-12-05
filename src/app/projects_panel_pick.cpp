// Folder picker for "Add project…" (app/projects_panel.h): the shell's IFileOpenDialog in folder mode, run on a
// worker thread with its own STA so the ImGui frame loop never blocks inside a modal dialog. The main window is the
// owner (disabled while the dialog is up); the result is handed back under a lock and the UI is woken.
#include "app/projects_panel.h"
#include "app/app.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "zc/str.h"
#include "zc/timer.h"
#include <windows.h>
#include <shobjidl.h>
#include <atomic>

static std::atomic<bool> s_busy;
static SRWLOCK s_lock = SRWLOCK_INIT;
static char s_result[1024];         // guarded by s_lock; "" = none

static DWORD WINAPI pick_thread(void*) {
    char picked[1024] = {};
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
            FILEOPENDIALOGOPTIONS opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
            dlg->SetTitle(L"Add a project folder");
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->Show((HWND)app_hwnd())) && SUCCEEDED(dlg->GetResult(&item))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    utf8_from_wide_trunc(picked, sizeof(picked), path);
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            dlg->Release();
        }
        CoUninitialize();
    }
    if (picked[0]) {
        AcquireSRWLockExclusive(&s_lock);
        str_copy(s_result, sizeof(s_result), picked);
        ReleaseSRWLockExclusive(&s_lock);
    }
    s_busy = false;
    app_wake();
    return 0;
}

void prj_pick_start() {
    if (s_busy.exchange(true)) return;
    HANDLE t = CreateThread(nullptr, 0, pick_thread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    else s_busy = false;
}

bool prj_pick_take(char* out, u32 cap) {
    AcquireSRWLockExclusive(&s_lock);
    const bool any = s_result[0] != 0;
    if (any) {
        str_copy(out, cap, s_result);
        s_result[0] = 0;
    }
    ReleaseSRWLockExclusive(&s_lock);
    return any;
}

void prj_add_folder(const char* path) {
    Project* p = projects_add(&g_projects, path, "");
    if (!p) {
        sessui_flash("Couldn't add that folder as a project.", true);
        return;
    }
    p->last_used_ms = tr_now_ms();
    char id[PROJECT_ID_LEN];
    str_copy(id, sizeof(id), p->id);
    state_projects_changed();
    prj_sessions_invalidate(id);
    state_new_session(id);
}

APP_HOOK(projects_pick_frame, HOOK_FRAME) {
    char path[1024];
    if (prj_pick_take(path, sizeof(path))) prj_add_folder(path);
}
