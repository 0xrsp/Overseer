#pragma once
// Native folder / file picker (IFileOpenDialog) that never blocks the ImGui frame: the dialog runs on its own STA
// thread, owned by (and disabling) the main window, and the result is picked up on a later frame. One dialog at a
// time. UI thread only.
//
//     if (ImGui::Button("Add folder…")) folder_pick("Add a folder", nullptr, on_folder, user);   // callback form
//
//     s_ticket = folder_pick_start("Add a folder", nullptr);                                      // polling form
//     ... each frame: char path[1024]; if (folder_pick_poll(s_ticket, path, sizeof(path)) == PICK_DONE) use(path);
#include "core/types.h"

enum PickKind : u8 {
    PICK_FOLDER,                // a folder
    PICK_EXE,                   // an .exe file
    PICK_FILES,                 // any files, multi-select: the result is the paths joined by '\n'
};
enum PickResult : u8 { PICK_PENDING, PICK_DONE, PICK_NONE };

// Opens the dialog. Returns a ticket, 0 when another dialog is open or it couldn't start.
u32 folder_pick_start(const char* title, const char* initial_dir, u8 kind = PICK_FOLDER);
// PICK_PENDING while open; PICK_DONE once with the UTF-8 path in out; PICK_NONE when cancelled / failed / unknown
// ticket. The ticket is forgotten after PICK_DONE / PICK_NONE.
u8 folder_pick_poll(u32 ticket, char* out, u32 cap);
bool folder_pick_busy();
// Callback form: `done` runs on the UI thread (end of a frame) with the picked path; never on cancel.
bool folder_pick(const char* title, const char* initial_dir, void (*done)(void* user, const char* path), void* user,
                 u8 kind = PICK_FOLDER);
