// STUB so the GUI links before the agent loop exists. The wave-2 loop agent deletes this file.
#include "agent/session.h"

void agent_set_wake(void (*)()) {}
AgentSession* sess_create(const char*, const SessionSettings*) { return nullptr; }
AgentSession* sess_open(const char*, const char*) { return nullptr; }
void sess_close(AgentSession*) {}
void sess_lock_read(AgentSession*) {}
void sess_unlock_read(AgentSession*) {}
const SessionHeader* sess_header(const AgentSession*) { static SessionHeader h; return &h; }
const Transcript* sess_transcript(const AgentSession*) { static Transcript t; return &t; }
const StreamAccum* sess_live(const AgentSession*) { return nullptr; }
const TodoList* sess_todos(const AgentSession*) { return nullptr; }
const SessStatus* sess_status(const AgentSession*) { static SessStatus st; return &st; }
const PermissionAsk* sess_permission(const AgentSession*) { return nullptr; }
const QuestionAsk* sess_question(const AgentSession*) { return nullptr; }
SessionSettings sess_settings(const AgentSession*) { return SessionSettings{}; }
bool sess_send(AgentSession*, const char*, const Attachment*, u32, const TurnContext*) { return false; }
void sess_stop(AgentSession*) {}
void sess_answer_permission(AgentSession*, u8, const char*) {}
bool sess_take_new_rule(AgentSession*, char*, u32) { return false; }
void sess_answer_question(AgentSession*, const char*) {}
void sess_set_settings(AgentSession*, const SessionSettings*) {}
void sess_set_title(AgentSession*, const char*) {}
bool sess_rewind(AgentSession*, u32, Vec<char>*) { return false; }
u32 sess_changed_files(AgentSession*, Vec<char>*) { return 0; }
bool sess_original(AgentSession*, const char*, Vec<char>*, bool*) { return false; }
