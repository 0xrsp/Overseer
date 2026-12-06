// User message context menu (app/chat_internal.h): Copy, Rewind to here… with a confirmation listing the files the
// rewind restores (sess_rewind_preview: exactly the checkpoint entries it restores). Rewinding keeps the messages
// before the chosen one and puts its text back into the composer. /rewind opens a picker of the user's messages.
#include "agent/attach.h"
#include "app/chat_internal.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/text_select.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static u32 s_menu_msg = ~0u;        // message the menu was opened on
static bool s_open_menu, s_open_confirm, s_open_picker, s_confirm_unsend;
static AgentSession* s_unsend_sess;
static AttachFile s_unsend_atts[CHAT_ATT_MAX];
static u32 s_unsend_att_count;
static Vec<char> s_files;           // NUL-separated paths (confirmation)
static u32 s_file_count;
static Vec<char> s_text;            // the message's text

static void clear_unsend_atts() {
    for (u32 i = 0; i < s_unsend_att_count; ++i) {
        attach_free(&s_unsend_atts[i]);
        s_unsend_atts[i] = {};
    }
    s_unsend_att_count = 0;
}

APP_HOOK(chat_rewind_shutdown, HOOK_SHUTDOWN) {
    clear_unsend_atts();
    vec_free(&s_files);
    vec_free(&s_text);
}

void chat_unsend_confirm(AgentSession* s, u32 msg, const char* text, AttachFile* atts, u32 att_count,
                         u32 file_count, const char* files, u32 files_bytes) {
    clear_unsend_atts();
    s_confirm_unsend = true;
    s_unsend_sess = s;
    s_menu_msg = msg;
    s_text.count = 0;
    if (text && text[0]) buf_append(&s_text, text, (u32)strlen(text));
    vec_push(&s_text, '\0');
    for (u32 i = 0; i < att_count; ++i) {
        if (s_unsend_att_count < CHAT_ATT_MAX) s_unsend_atts[s_unsend_att_count++] = atts[i];
        else attach_free(&atts[i]);
        atts[i] = {};
    }
    s_files.count = 0;
    if (files && files_bytes) buf_append(&s_files, files, files_bytes);
    s_file_count = file_count;
    s_open_confirm = true;
}

void chat_msg_menu_request(u32 msg) {
    if (chat_subview()) return;         // a subagent's messages aren't the chat's: nothing to rewind to
    s_menu_msg = msg;
    s_open_menu = true;
}

void chat_rewind_pick() { s_open_picker = true; }

static void prepare_confirm(const Transcript* t) {
    s_files.count = 0;
    AgentSession* s = chat_session_current();
    s_file_count = s ? sess_rewind_preview(s, s_menu_msg, &s_files) : sui_rewind_files(t, s_menu_msg, &s_files);
    s_text.count = 0;
    sui_msg_text(t, s_menu_msg, &s_text);
}

// One line of a message's text for the picker ("…" when cut).
static void first_line(const Transcript* t, u32 msg, char* out, u32 cap) {
    Vec<char> text = {};
    sui_msg_text(t, msg, &text);
    const char* s = text.data ? text.data : "";
    while (*s == ' ' || *s == '\n' || *s == '\r') ++s;
    u32 n = 0, chars = 0;
    for (; s[n] && s[n] != '\n' && s[n] != '\r' && n + 4 < cap; ++n)
        if (((u8)s[n] & 0xC0) != 0x80 && ++chars > 90) break;
    while (n > 0 && ((u8)s[n] & 0xC0) == 0x80) --n;
    memcpy(out, s, n);
    out[n] = 0;
    if (s[n] && n + 4 <= cap) memcpy(out + n, "\xE2\x80\xA6", 4);
    if (!out[0]) snprintf(out, cap, "(attachment)");
    vec_free(&text);
}

static void draw_picker(const Transcript* t, AgentSession* s) {
    if (s_open_picker) {
        if (s && t && !chat_running()) ImGui::OpenPopup("##rewind_pick");
        else sessui_flash(chat_running() ? "Stop the running turn before rewinding." : "Open a session to rewind it.", true);
        s_open_picker = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(px(chat_metrics().size * 28), 0), ImVec2(px(chat_metrics().size * 48), px(chat_metrics().size * 30)));
    if (!ImGui::BeginPopup("##rewind_pick")) return;
    ImGui::TextUnformatted("Rewind to before which message?");
    ImGui::Separator();
    u32 shown = 0;
    for (u32 m = t ? t->msgs.count : 0; m-- > 0 && shown < 40;) {
        if (!sui_is_prompt_msg(t, m)) continue;
        ++shown;
        char line[400];
        first_line(t, m, line, sizeof(line));
        ImGui::PushID((int)m);
        if (ImGui::Selectable(line)) {
            s_menu_msg = m;
            prepare_confirm(t);
            s_open_confirm = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopID();
    }
    if (!shown) ImGui::TextDisabled("No messages to rewind to.");
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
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
    draw_picker(t, s);
    if (s_open_menu) {
        ImGui::OpenPopup("##msg_menu");
        s_open_menu = false;
    }
    if (ImGui::BeginPopup("##msg_menu")) {
        if (textsel_has() && ImGui::MenuItem("Copy", "Ctrl+C")) textsel_copy();
        if (s_menu_msg != ~0u) {        // ~0u: opened on a selection outside the user's messages
            const bool valid = t && s_menu_msg < t->msgs.count && sui_is_prompt_msg(t, s_menu_msg);
            if (ImGui::MenuItem("Copy text", nullptr, false, valid)) {
                Vec<char> text = {};
                sui_msg_text(t, s_menu_msg, &text);
                if (text.data) ImGui::SetClipboardText(text.data);
                vec_free(&text);
            }
            const bool running = chat_running();
            if (ImGui::MenuItem("Rewind to here\xE2\x80\xA6", nullptr, false, valid && s && !running)) {
                clear_unsend_atts();
                s_confirm_unsend = false;
                s_unsend_sess = nullptr;
                prepare_confirm(t);
                s_open_confirm = true;
            }
            if (!s) theme_help("Open a session to rewind it");
            else if (running) theme_help("Stop the running turn first");
        }
        ImGui::EndPopup();
    }
    if (s_open_confirm) {
        ImGui::OpenPopup("##confirm_rewind");
        s_open_confirm = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(px(chat_metrics().size * 24), 0), ImVec2(px(chat_metrics().size * 44), FLT_MAX));
    const char* title = s_confirm_unsend ? "Unsend message?###confirm_rewind" : "Rewind to here?###confirm_rewind";
    if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + px(chat_metrics().size * 40));
        ImGui::TextUnformatted(s_confirm_unsend
                                   ? "This message and everything after it are removed from the session. Its contents go back into the input box."
                                   : "This message and everything after it are removed from the session. Its text goes back into the input box.");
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
        if (ui_button(s_confirm_unsend ? "Unsend" : "Rewind", UI_BTN_FILLED) || ImGui::IsKeyPressed(ImGuiKey_Enter)) {
            if (s_confirm_unsend) {
                sessui_confirm_unsend(s_unsend_sess ? s_unsend_sess : s, s_menu_msg, s_text.data ? s_text.data : "", s_unsend_atts,
                                      s_unsend_att_count);
                s_unsend_att_count = 0;
            } else if (s) {
                sessui_queue_rewind(s, s_menu_msg, s_text.data ? s_text.data : "");
            }
            s_confirm_unsend = false;
            s_unsend_sess = nullptr;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            clear_unsend_atts();
            s_confirm_unsend = false;
            s_unsend_sess = nullptr;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}
