#pragma once
// Openers for the app's floating windows, callable from any panel (UI thread). Implemented by the accounts /
// settings code (app/accounts_ui*, settings_ui*, project_settings*).
void accounts_ui_open();                        // Accounts manager
void settings_ui_open();                        // Settings (general, instructions, permissions, MCP, preamble)
void project_settings_open(const char* project_id);
bool first_run_is_open();                       // Setup wizard (app/first_run.cpp)
