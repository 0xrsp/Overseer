// User message context menu (app/chat_internal.h): Copy, Rewind to here… with a confirmation listing the files the
// rewind restores. Rewinding keeps the messages before the chosen one and puts its text back into the composer.
#include "app/chat_internal.h"
#include "app/md_flow.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/theme.h"
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static u32 s_menu_msg = ~0u;        // message the menu was opened on
static bool s_open_menu, s_open_confirm;
static Vec<char> s_files;           // NUL-separated paths (confirmation)
static u32 s_file_count;
static Vec<char> s_text;            // the message's text

void chat_msg_menu_request(u32 msg) {
    s_menu_msg = msg;
    s_open_menu = true;
}

static void prepare_confirm(const Transcript* t) {
    s_files.count = 0;
    s_file_count = sui_rewind_files(t, s_menu_msg, &s_files);
    s_text.count = 0;
    sui_msg_text(t, s_menu_msg, &s_text);
}

// Dev: ADE_DEMO_REWIND=<msg> opens the confirmation for message <msg> once the session's turn has ended;
// ADE_DEMO_REWIND=<msg>! rewinds right away.
static void demo_rewind(const Transcript* t, AgentSession* s) {
    static bool s_done;
    char v[16];
    if (s_done || !s || !t || chat_running()) return;
    const DWORD n = GetEnvironmentVariableA("ADE_DEMO_REWIND", v, sizeof(v));
    if (!n || n >= sizeof(v)) {
        s_done = true;
        return;
    }
    const u32 msg = (u32)atoi(v);
    if (t->msgs.count < msg + 3 || !sui_is_prompt_msg(t, msg)) return;     // wait for the turn's answer
    s_done = true;
    s_menu_msg = msg;
    prepare_confirm(t);
    if (strchr(v, '!')) sessui_queue_rewind(s, msg, s_text.data ? s_text.data : "");
    else s_open_confirm = true;
}

void chat_rewind_draw() {
    const Transcript* t = chat_transcript();
    AgentSession* s = chat_session_current();
    demo_rewind(t, s);
    if (s_open_menu) {
        ImGui::OpenPopup("##msg_menu");
        s_open_menu = false;
    }
    if (ImGui::BeginPopup("##msg_menu")) {
        const bool valid = t && s_menu_msg < t->msgs.count && sui_is_prompt_msg(t, s_menu_msg);
        if (ImGui::MenuItem("Copy text", nullptr, false, valid)) {
            Vec<char> text = {};
            sui_msg_text(t, s_menu_msg, &text);
            if (text.data) ImGui::SetClipboardText(text.data);
            vec_free(&text);
        }
        const bool running = chat_running();
        if (ImGui::MenuItem("Rewind to here\xE2\x80\xA6", nullptr, false, valid && s && !running)) {
            prepare_confirm(t);
            s_open_confirm = true;
        }
        if (!s) theme_help("Open a session to rewind it");
        else if (running) theme_help("Stop the running turn first");
        ImGui::EndPopup();
    }
    if (s_open_confirm) {
        ImGui::OpenPopup("Rewind to here?");
        s_open_confirm = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(px(chat_metrics().size * 24), 0), ImVec2(px(chat_metrics().size * 44), FLT_MAX));
    if (ImGui::BeginPopupModal("Rewind to here?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + px(chat_metrics().size * 40));
        ImGui::TextUnformatted("This message and everything after it are removed from the session. Its text goes back into the input box.");
        ImGui::Spacing();
        if (s_file_count) {
            ImGui::Text("Files restored to their state before this message (%u):", s_file_count);
            ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
            u32 shown = 0;
            for (u32 i = 0; i < s_files.count && shown < 20; ++shown) {
                const char* p = s_files.data + i;
                ImGui::BulletText("%s", p);
                i += (u32)strlen(p) + 1;
            }
            if (s_file_count > 20) ImGui::BulletText("\xE2\x80\xA6 and %u more", s_file_count - 20);
            ImGui::PopStyleColor();
        } else {
            ImGui::TextUnformatted("No file edits after this message.");
        }
        ImGui::PushStyleColor(ImGuiCol_Text, g_pal.warn);
        ImGui::TextUnformatted("Effects of shell commands (installs, deleted or generated files) aren't undone.");
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, g_pal.primary);
        ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_primary);
        if (ImGui::Button("Rewind") || ImGui::IsKeyPressed(ImGuiKey_Enter)) {
            if (s) sessui_queue_rewind(s, s_menu_msg, s_text.data ? s_text.data : "");
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}
