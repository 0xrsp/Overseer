// Pure detection of harness subagents / workers and background shell tasks (agent/harness_tasks.h).
#include "agent/harness_tasks.h"
#include "zc/json.h"
#include "zc/str.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

// Case-insensitive substring search inside a bounded string.
const char* find_ci(const char* hay, u32 hay_len, const char* needle) {
    if (!hay || !needle || !*needle) return nullptr;
    const u32 nlen = (u32)strlen(needle);
    if (nlen > hay_len) return nullptr;
    for (u32 i = 0; i + nlen <= hay_len; ++i) {
        u32 j = 0;
        for (; j < nlen; ++j)
            if (tolower((unsigned char)hay[i + j]) != tolower((unsigned char)needle[j])) break;
        if (j == nlen) return hay + i;
    }
    return nullptr;
}

const char* find_ci_s(const char* hay, const char* needle) {
    return hay ? find_ci(hay, (u32)strlen(hay), needle) : nullptr;
}

bool name_has_word(const char* s, const char* word) {
    if (!s || !*s) return false;
    const u32 wlen = (u32)strlen(word);
    for (const char* p = s; *p; ++p) {
        const char* hit = find_ci_s(p, word);
        if (!hit) return false;
        const bool left_ok = hit == s || (!isalnum((unsigned char)hit[-1]) && hit[-1] != '_');
        const char r = hit[wlen];
        const bool right_ok = !r || (!isalnum((unsigned char)r) && r != '_');
        if (left_ok && right_ok) return true;
        p = hit;
    }
    return false;
}

bool tool_matches(const char* name, const char* title, const char* word) {
    return name_has_word(name, word) || name_has_word(title, word);
}

const char* jstr(const JsonDoc* d, u32 obj, const char* key) {
    const u32 n = json_get(d, obj, key);
    return json_kind(d, n) == JSON_STRING ? json_str(d, n) : "";
}

bool jbool(const JsonDoc* d, u32 obj, const char* key, bool def) {
    bool v = def;
    json_bool(d, json_get(d, obj, key), &v);
    return v;
}

void clean_line(char* dst, u32 cap, const char* src) {
    if (!cap) return;
    if (!src) { dst[0] = 0; return; }
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') ++src;
    u32 o = 0;
    for (; *src && o + 1 < cap; ++src) {
        if (*src == '\r' || *src == '\n') break;
        dst[o++] = *src == '\t' ? ' ' : *src;
    }
    while (o && dst[o - 1] == ' ') --o;
    dst[o] = 0;
}

// Extracts one token (id) after `marker` in `text`, stopping at whitespace, quotes, or trailing punctuation.
bool extract_token_after(const char* text, u32 len, const char* marker, char* out, u32 cap) {
    out[0] = 0;
    const char* p = find_ci(text, len, marker);
    if (!p) return false;
    const char* end = text + len;
    p += strlen(marker);
    while (p < end && (*p == ' ' || *p == '\t' || *p == ':' || *p == '"' || *p == '\'' || *p == '`')) ++p;
    u32 o = 0;
    while (p < end && o + 1 < cap) {
        const unsigned char c = (unsigned char)*p;
        if (c <= ' ' || c == '"' || c == '\'' || c == '`' || c == ',' || c == ';' || c == ')' || c == ']' || c == '}') break;
        out[o++] = *p++;
    }
    while (o && (out[o - 1] == '.' || out[o - 1] == ':' || out[o - 1] == ';')) --o;
    out[o] = 0;
    return o > 0;
}

int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Extracts a file path (or file:/// URL) after `marker` up to end of line / closing bracket / quote.
bool extract_path_after(const char* text, u32 len, const char* marker, char* out, u32 cap) {
    out[0] = 0;
    const char* p = find_ci(text, len, marker);
    if (!p) return false;
    const char* end = text + len;
    p += strlen(marker);
    while (p < end && (*p == ' ' || *p == '\t' || *p == '"' || *p == '\'' || *p == '`')) ++p;
    if (p + 8 <= end && !_strnicmp(p, "file:///", 8)) p += 8;
    else if (p + 7 <= end && !_strnicmp(p, "file://", 7)) p += 7;
    u32 o = 0;
    while (p < end && o + 1 < cap) {
        if (*p == '\r' || *p == '\n' || *p == '"' || *p == '\'' || *p == '`' || *p == ')' || *p == ']') break;
        if (*p == '%' && p + 2 < end) {
            const int hi = hex_val(p[1]), lo = hex_val(p[2]);
            if (hi >= 0 && lo >= 0) {
                out[o++] = (char)((hi << 4) | lo);
                p += 3;
                continue;
            }
        }
        out[o++] = *p++;
    }
    while (o && (out[o - 1] == ' ' || out[o - 1] == '.' || out[o - 1] == ',')) --o;
    out[o] = 0;
    return o > 0;
}

bool extract_xml_tag(const char* text, u32 len, const char* open_tag, const char* close_tag, char* out, u32 cap) {
    out[0] = 0;
    const char* a = find_ci(text, len, open_tag);
    if (!a) return false;
    a += strlen(open_tag);
    const u32 rem = (u32)((text + len) - a);
    const char* b = find_ci(a, rem, close_tag);
    if (!b || b <= a) return false;
    while (a < b && (*a == ' ' || *a == '\t' || *a == '\r' || *a == '\n')) ++a;
    while (b > a && (b[-1] == ' ' || b[-1] == '\t' || b[-1] == '\r' || b[-1] == '\n')) --b;
    u32 n = (u32)(b - a);
    if (n >= cap) n = cap - 1;
    memcpy(out, a, n);
    out[n] = 0;
    return n > 0;
}

bool parse_exit_code(const char* text, u32 len, i32* code) {
    static const char* const KEYS[] = { "exit code ", "exit code: ", "exit_code\":", "exitCode\":", "code " };
    for (u32 i = 0; i < ARRAY_COUNT(KEYS); ++i) {
        const char* p = find_ci(text, len, KEYS[i]);
        if (!p) continue;
        p += strlen(KEYS[i]);
        while (p < text + len && (*p == ' ' || *p == ':')) ++p;
        if (p < text + len && (*p == '-' || isdigit((unsigned char)*p))) {
            *code = (i32)strtol(p, nullptr, 10);
            return true;
        }
    }
    return false;
}

bool is_valid_id(const char* s) {
    if (!s || !isalnum((unsigned char)s[0])) return false;
    for (const char* p = s; *p; ++p) {
        const unsigned char c = (unsigned char)*p;
        if (c == '/') {
            if (!isalnum((unsigned char)p[1])) return false;
            continue;
        }
        if (!isalnum(c) && c != '-' && c != '_') return false;
    }
    return true;
}

bool starts_ci(const char* s, u32 len, const char* prefix) {
    const u32 plen = (u32)strlen(prefix);
    if (plen > len) return false;
    for (u32 i = 0; i < plen; ++i)
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)prefix[i])) return false;
    return true;
}

// Skips leading whitespace and "[terminal ...]\n" lines prepended by harness_events render_result.
void skip_preamble(const char** text, u32* len) {
    const char* p = *text;
    const char* end = p + *len;
    for (;;) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
        if (p < end && starts_ci(p, (u32)(end - p), "[terminal ")) {
            const char* nl = (const char*)memchr(p, '\n', (size_t)(end - p));
            if (!nl) { p = end; break; }
            p = nl + 1;
            continue;
        }
        break;
    }
    *text = p;
    *len = (u32)(end - p);
}

// Claude Bash prints "Command running in background with ID: <id>" at the start of the result
// (or at column 0 of the trailing line when backgrounded mid-run).
bool detect_claude_bg(const char* text, u32 len, char* ext_id, u32 id_cap) {
    ext_id[0] = 0;
    if (!text || !len) return false;
    skip_preamble(&text, &len);
    static const char PFX[] = "Command running in background with ID:";
    if (starts_ci(text, len, PFX) && extract_token_after(text, len, "with ID:", ext_id, id_cap) && is_valid_id(ext_id))
        return true;
    u32 end = len;
    while (end && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' || text[end - 1] == '\n')) --end;
    u32 line = end;
    while (line && text[line - 1] != '\n') --line;
    if (line > 0 && starts_ci(text + line, end - line, PFX) &&
        extract_token_after(text + line, end - line, "with ID:", ext_id, id_cap) && is_valid_id(ext_id))
        return true;
    ext_id[0] = 0;
    return false;
}

// Antigravity run_command prints e.g. "Tool is running as a background task with task id: <id>."
// on the first line of the result (foreground runs start with "Command exited with code ...").
bool detect_agy_bg(const char* text, u32 len, char* ext_id, u32 id_cap) {
    ext_id[0] = 0;
    if (!text || !len) return false;
    skip_preamble(&text, &len);
    if (starts_ci(text, len, "Command exited with code")) return false;
    u32 first_len = 0;
    while (first_len < len && text[first_len] != '\r' && text[first_len] != '\n') ++first_len;
    if (find_ci(text, first_len, "background task") &&
        extract_token_after(text, first_len, "task id:", ext_id, id_cap) && is_valid_id(ext_id))
        return true;
    ext_id[0] = 0;
    return false;
}

}  // namespace

bool htask_detect_subagent(const char* tool_name, const char* title, const char* raw_input, u32 raw_input_len,
                           const char* result_text, u32 result_len, bool is_final, bool failed, HarnessSubEvent* out) {
    *out = {};
    JsonDoc doc = {};
    const bool has_json = raw_input && raw_input_len && json_parse(&doc, raw_input, raw_input_len) && json_kind(&doc, 0) == JSON_OBJECT;
    const u32 root = has_json ? 0u : JSON_NONE;

    bool matched = false;

    // 1. Antigravity: invoke_subagent
    if (tool_matches(tool_name, title, "invoke_subagent") && has_json &&
        (jstr(&doc, root, "Prompt")[0] || jstr(&doc, root, "TypeName")[0] || jstr(&doc, root, "Role")[0])) {
        out->action = HSUB_START;
        out->async_launch = true;
        const char* role = has_json ? jstr(&doc, root, "Role") : "";
        const char* type = has_json ? jstr(&doc, root, "TypeName") : "";
        const char* prompt = has_json ? jstr(&doc, root, "Prompt") : "";
        clean_line(out->desc, sizeof(out->desc), role[0] ? role : type[0] ? type : "subagent");
        str_copy(out->prompt, sizeof(out->prompt), prompt);
        if (result_text && result_len) {
            if (!extract_token_after(result_text, result_len, "conversationId", out->agent_id, sizeof(out->agent_id)))
                extract_token_after(result_text, result_len, "conversation_id", out->agent_id, sizeof(out->agent_id));
        }
        matched = true;
    }
    // 2. Antigravity: manage_subagents (kill / kill_all)
    else if (tool_matches(tool_name, title, "manage_subagents") && has_json && is_final && !failed) {
        const char* act = jstr(&doc, root, "Action");
        if (!strcmp(act, "kill_all")) {
            out->action = HSUB_STOP_ALL;
            matched = true;
        } else if (!strcmp(act, "kill")) {
            out->action = HSUB_STOP;
            const u32 ids = json_get(&doc, root, "ConversationIds");
            if (json_kind(&doc, ids) == JSON_ARRAY) {
                for (u32 n = doc.nodes.data[ids].first; n != JSON_NONE && out->name_count < ARRAY_COUNT(out->names);
                     n = doc.nodes.data[n].next) {
                    if (json_kind(&doc, n) == JSON_STRING && *json_str(&doc, n))
                        str_copy(out->names[out->name_count++], sizeof(out->names[0]), json_str(&doc, n));
                }
            }
            matched = out->name_count > 0;
        }
    }
    // 3. Antigravity: swarm (add / kill)
    else if (tool_matches(tool_name, title, "swarm") && has_json) {
        const char* act = jstr(&doc, root, "action");
        const char* wname = jstr(&doc, root, "name");
        if (!strcmp(act, "add") && wname[0]) {
            out->action = HSUB_START;
            out->async_launch = true;
            clean_line(out->desc, sizeof(out->desc), wname);
            str_copy(out->prompt, sizeof(out->prompt), jstr(&doc, root, "brief"));
            const u32 tasks = json_get(&doc, root, "tasks");
            u32 shard = 0;
            if (json_kind(&doc, tasks) == JSON_ARRAY) {
                for (u32 n = doc.nodes.data[tasks].first; n != JSON_NONE; n = doc.nodes.data[n].next) ++shard;
            }
            u64 nval = 0;
            if (!shard && json_u64(&doc, json_get(&doc, root, "n"), &nval) && nval > 1) shard = (u32)(nval > 8 ? 8 : nval);
            if (shard > 8) shard = 8;
            if (shard > 0) {
                for (u32 i = 0; i < shard; ++i)
                    snprintf(out->names[out->name_count++], sizeof(out->names[0]), "%s-%u", wname, i + 1);
            } else {
                str_copy(out->names[out->name_count++], sizeof(out->names[0]), wname);
            }
            matched = true;
        } else if (!strcmp(act, "kill") && wname[0] && is_final && !failed) {
            out->action = HSUB_STOP;
            str_copy(out->names[out->name_count++], sizeof(out->names[0]), wname);
            matched = true;
        }
    }
    // 4. Claude Code Agent / Task (fallback when RFD subagent_update isn't active) or Codex spawn_agent
    else if ((tool_matches(tool_name, title, "spawn_agent") && has_json &&
              (jstr(&doc, root, "prompt")[0] || jstr(&doc, root, "message")[0] || jstr(&doc, root, "task")[0] || jstr(&doc, root, "role")[0])) ||
             ((tool_matches(tool_name, title, "Agent") || tool_matches(tool_name, title, "Task")) && has_json &&
              (jstr(&doc, root, "prompt")[0] || jstr(&doc, root, "subagent_type")[0])) ||
             (has_json && jstr(&doc, root, "subagent_type")[0] && jstr(&doc, root, "prompt")[0])) {
        out->action = HSUB_START;
        const char* desc = has_json ? jstr(&doc, root, "description") : "";
        const char* name = has_json ? jstr(&doc, root, "name") : "";
        const char* role = has_json ? jstr(&doc, root, "role") : "";
        const char* sub_type = has_json ? jstr(&doc, root, "subagent_type") : "";
        const char* prompt = has_json ? jstr(&doc, root, "prompt") : "";
        if (!prompt[0] && has_json) prompt = jstr(&doc, root, "message");
        if (!prompt[0] && has_json) prompt = jstr(&doc, root, "task");
        const char* label = name[0] ? name : desc[0] ? desc : role[0] ? role : sub_type[0] ? sub_type : "subagent";
        clean_line(out->desc, sizeof(out->desc), label);
        str_copy(out->prompt, sizeof(out->prompt), prompt);
        out->async_launch = has_json && jbool(&doc, root, "run_in_background", false);
        if (result_text && result_len) {
            if (find_ci(result_text, result_len, "Async agent launched") || find_ci(result_text, result_len, "running in background"))
                out->async_launch = true;
            if (!extract_token_after(result_text, result_len, "agentId", out->agent_id, sizeof(out->agent_id)))
                extract_token_after(result_text, result_len, "agent_id", out->agent_id, sizeof(out->agent_id));
        }
        matched = true;
    } else if ((tool_matches(tool_name, title, "close_agent") || tool_matches(tool_name, title, "kill_agent")) &&
               has_json && is_final && !failed) {
        const char* id = jstr(&doc, root, "agent_id");
        if (!id[0]) id = jstr(&doc, root, "id");
        if (id[0]) {
            out->action = HSUB_STOP;
            str_copy(out->names[out->name_count++], sizeof(out->names[0]), id);
            matched = true;
        }
    }

    json_free(&doc);
    return matched;
}

bool htask_detect_bgjob(const char* tool_name, const char* title, const char* raw_input, u32 raw_input_len,
                        const char* result_text, u32 result_len, bool is_final, bool failed, HarnessBgEvent* out) {
    *out = {};
    JsonDoc doc = {};
    const bool has_json = raw_input && raw_input_len && json_parse(&doc, raw_input, raw_input_len) && json_kind(&doc, 0) == JSON_OBJECT;
    const u32 root = has_json ? 0u : JSON_NONE;

    bool matched = false;

    // 1. Claude Code TaskStop / KillShell
    if ((tool_matches(tool_name, title, "TaskStop") || tool_matches(tool_name, title, "KillShell")) &&
        has_json && is_final && !failed) {
        const char* id = jstr(&doc, root, "task_id");
        if (!id[0]) id = jstr(&doc, root, "shell_id");
        if (!id[0]) id = jstr(&doc, root, "id");
        if (id[0]) {
            out->action = HBG_KILLED;
            str_copy(out->ext_id, sizeof(out->ext_id), id);
            matched = true;
        }
    }
    // 2. Claude Code TaskOutput (detect completion)
    else if (tool_matches(tool_name, title, "TaskOutput") && has_json && is_final && result_text && result_len) {
        const char* id = jstr(&doc, root, "task_id");
        if (id[0]) {
            const bool killed = find_ci(result_text, result_len, "status: killed") || find_ci(result_text, result_len, "\"status\":\"killed\"") ||
                                find_ci(result_text, result_len, "status: stopped");
            const bool done = killed || find_ci(result_text, result_len, "status: completed") ||
                              find_ci(result_text, result_len, "\"status\":\"completed\"") ||
                              find_ci(result_text, result_len, "status: failed") ||
                              find_ci(result_text, result_len, "\"status\":\"failed\"") ||
                              find_ci(result_text, result_len, "has exited") ||
                              find_ci(result_text, result_len, "exited with");
            if (done) {
                out->action = killed ? HBG_KILLED : HBG_EXITED;
                str_copy(out->ext_id, sizeof(out->ext_id), id);
                parse_exit_code(result_text, result_len, &out->exit_code);
                matched = true;
            }
        }
    }
    // 3. Antigravity manage_task (kill / status)
    else if (tool_matches(tool_name, title, "manage_task") && has_json && is_final && !failed) {
        const char* act = jstr(&doc, root, "Action");
        const char* id = jstr(&doc, root, "TaskId");
        if (id[0] && !strcmp(act, "kill")) {
            out->action = HBG_KILLED;
            str_copy(out->ext_id, sizeof(out->ext_id), id);
            matched = true;
        } else if (id[0] && !strcmp(act, "status") && result_text && result_len) {
            if (find_ci(result_text, result_len, "exited") || find_ci(result_text, result_len, "completed") ||
                find_ci(result_text, result_len, "finished") || find_ci(result_text, result_len, "not running") ||
                find_ci(result_text, result_len, "no longer running") || find_ci(result_text, result_len, "terminated")) {
                out->action = HBG_EXITED;
                str_copy(out->ext_id, sizeof(out->ext_id), id);
                parse_exit_code(result_text, result_len, &out->exit_code);
                matched = true;
            }
        } else if (!strcmp(act, "list") && result_text && result_len &&
                   find_ci(result_text, result_len, "No background tasks are currently running")) {
            out->action = HBG_EXITED;
            str_copy(out->ext_id, sizeof(out->ext_id), "*");
            matched = true;
        }
    }
    // 4. Background shell start: Claude Bash (run_in_background / "Command running in background with ID:")
    //    or Antigravity run_command (IsDaemon / first-line "background task with task id:").
    //    Requires a real shell input (command / CommandLine) and anchored status text so file reads,
    //    diffs, and grep output mentioning these markers never register phantom tasks.
    else if (!failed && has_json && !tool_matches(tool_name, title, "SlashCommand")) {
        const char* cmd_claude = jstr(&doc, root, "command");
        const char* cmd_agy = jstr(&doc, root, "CommandLine");
        const char* cmd = cmd_claude[0] ? cmd_claude : cmd_agy;
        if (cmd[0]) {
            const char* desc = jstr(&doc, root, "description");
            if (!desc[0]) desc = jstr(&doc, root, "toolSummary");
            const bool req_bg = (cmd_claude[0] && jbool(&doc, root, "run_in_background", false)) ||
                                (cmd_agy[0] && jbool(&doc, root, "IsDaemon", false));
            char bg_id[sizeof(out->ext_id)] = "";
            const bool res_bg = cmd_claude[0] ? detect_claude_bg(result_text, result_len, bg_id, sizeof(bg_id))
                                              : detect_agy_bg(result_text, result_len, bg_id, sizeof(bg_id));
            if (req_bg || res_bg) {
                out->action = HBG_START;
                clean_line(out->command, sizeof(out->command), cmd);
                clean_line(out->description, sizeof(out->description), desc);
                if (bg_id[0]) {
                    str_copy(out->ext_id, sizeof(out->ext_id), bg_id);
                } else if (result_text && result_len) {
                    char tok[sizeof(out->ext_id)] = "";
                    if ((extract_token_after(result_text, result_len, "with ID:", tok, sizeof(tok)) ||
                         extract_token_after(result_text, result_len, "task id:", tok, sizeof(tok))) &&
                        is_valid_id(tok))
                        str_copy(out->ext_id, sizeof(out->ext_id), tok);
                }
                if (result_text && result_len) {
                    if (!extract_path_after(result_text, result_len, "Output is being written to:", out->log_path, sizeof(out->log_path)))
                        extract_path_after(result_text, result_len, "Task logs are available at:", out->log_path, sizeof(out->log_path));
                }
                matched = true;
            }
        }
    }

    json_free(&doc);
    return matched;
}

bool htask_detect_notification(const char* text, u32 len, HarnessBgEvent* out) {
    *out = {};
    if (!text || !len) return false;
    if (find_ci(text, len, "<task-notification>")) {
        if (!extract_xml_tag(text, len, "<task-id>", "</task-id>", out->ext_id, sizeof(out->ext_id))) return false;
        char status[64] = "";
        extract_xml_tag(text, len, "<status>", "</status>", status, sizeof(status));
        if (!strcmp(status, "killed") || !strcmp(status, "stopped") || !strcmp(status, "cancelled"))
            out->action = HBG_KILLED;
        else if (!strcmp(status, "completed") || !strcmp(status, "failed")) {
            out->action = HBG_EXITED;
            out->exit_code = !strcmp(status, "failed") ? 1 : 0;
            parse_exit_code(text, len, &out->exit_code);
        } else {
            return false;
        }
        return true;
    }
    if (find_ci(text, len, "<SYSTEM_MESSAGE>")) {
        if (!extract_token_after(text, len, "Task id", out->ext_id, sizeof(out->ext_id)) || !is_valid_id(out->ext_id)) {
            out->ext_id[0] = 0;
            return false;
        }
        if (find_ci(text, len, "finished with result") || find_ci(text, len, "Command exited with code")) {
            out->action = HBG_EXITED;
            out->exit_code = 0;
            parse_exit_code(text, len, &out->exit_code);
            return true;
        }
        if (find_ci(text, len, "was killed") || find_ci(text, len, "was terminated") || find_ci(text, len, "status: killed")) {
            out->action = HBG_KILLED;
            return true;
        }
        out->ext_id[0] = 0;
    }
    return false;
}
