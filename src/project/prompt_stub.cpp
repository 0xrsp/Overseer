// STUB so callers link before prompt assembly exists. The wave-2 prompt agent deletes this file.
#include "project/prompt.h"

const char* prompt_default_preamble() { return ""; }

bool prompt_build(const PromptInputs*, Vec<char>* cached, Vec<char>* rest) {
    vec_push(cached, (char)0);
    vec_push(rest, (char)0);
    return true;
}

void prompt_instructions_changed_note(const PromptInputs*, Vec<char>*) {}
