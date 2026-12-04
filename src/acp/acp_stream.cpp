// ACP message / thought chunks → llm/stream.h events, so harness turns reuse the StreamAccum (see acp.h).
#include "acp/acp.h"
#include <string.h>

void acp_stream_init(AcpStreamState* s) {
    *s = {};
    s->open_kind = 0xFF;
}

static void emit(const StreamSink* sink, StreamEvent* ev) {
    sink_emit(sink, ev);
}

static void close_block(AcpStreamState* s, const StreamSink* sink) {
    if (s->open_kind == 0xFF) return;
    StreamEvent ev = {};
    ev.kind = SEV_BLOCK_STOP;
    ev.index = s->open_index;
    emit(sink, &ev);
    s->open_kind = 0xFF;
}

static void start(AcpStreamState* s, const StreamSink* sink) {
    if (s->started) return;
    s->started = true;
    StreamEvent ev = {};
    ev.kind = SEV_START;
    ev.text = "";
    emit(sink, &ev);
}

void acp_update_to_stream(AcpStreamState* s, const AcpUpdate* u, const StreamSink* sink) {
    if (u->kind != ACP_UPD_AGENT_CHUNK && u->kind != ACP_UPD_THOUGHT_CHUNK) return;
    if (u->content.type != ACP_TEXT || !u->content.text_len) return;
    start(s, sink);
    const u8 kind = u->kind == ACP_UPD_AGENT_CHUNK ? PART_TEXT : PART_THINKING;
    const char* mid = u->message_id ? u->message_id : "";
    // A new block when the kind changes or the agent starts a new message.
    if (s->open_kind != kind || (mid[0] && strcmp(mid, s->message_id))) {
        close_block(s, sink);
        StreamEvent ev = {};
        ev.kind = SEV_BLOCK_START;
        ev.part_kind = kind;
        ev.index = s->open_index = s->next_index++;
        emit(sink, &ev);
        s->open_kind = kind;
        strncpy_s(s->message_id, mid, _TRUNCATE);
    }
    StreamEvent ev = {};
    ev.kind = SEV_DELTA;
    ev.index = s->open_index;
    ev.text = u->content.text;
    ev.len = u->content.text_len;
    emit(sink, &ev);
}

u8 acp_stop_reason(u8 acp_stop) {
    switch (acp_stop) {
        case ACP_STOP_END_TURN: return STOP_END;
        case ACP_STOP_MAX_TOKENS: return STOP_MAX_TOKENS;
        case ACP_STOP_MAX_TURN_REQUESTS: return STOP_PAUSE;    // a turn limit: the user may continue
        case ACP_STOP_REFUSAL: return STOP_REFUSAL;
        case ACP_STOP_CANCELLED: return STOP_CANCELLED;
        default: return STOP_ERROR;
    }
}

void acp_stream_finish(AcpStreamState* s, u8 acp_stop, const char* error, const StreamSink* sink) {
    start(s, sink);
    close_block(s, sink);
    StreamEvent ev = {};
    if (acp_stop == ACP_STOP_ERROR) {
        ev.kind = SEV_ERROR;
        ev.text = error ? error : "";
        ev.len = (u32)strlen(ev.text);
    } else {
        ev.kind = SEV_STOP;
        ev.stop = acp_stop_reason(acp_stop);
    }
    emit(sink, &ev);
}
