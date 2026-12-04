#pragma once
// Demo content for the Chat panel when nothing else is wired up (and for screenshots): a rich transcript plus a
// fake live stream that types out a reply. ADE_DEMO_MESSAGES=<n> repeats the transcript to n messages (stress).
#include "core/types.h"

struct Transcript;
struct StreamAccum;
struct ChatComposerModel;

const Transcript* demo_transcript();
// The fake reply being streamed (advances with time); null when idle. *running = a turn is in progress.
const StreamAccum* demo_live(bool* running);
void demo_send(const char* text);   // appends a user message and starts a new fake reply
void demo_stop();                   // cancels the fake reply
void demo_composer(ChatComposerModel* m);  // example selector contents
