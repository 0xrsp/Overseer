#pragma once
// Search all chats dialog (Ctrl+Shift+F, View > Search all chats…): full-text search across every saved and open
// conversation using text/chat_search.h + project/session_search.h on a background worker thread.

void chat_search_ui_open();
bool chat_search_ui_is_open();
