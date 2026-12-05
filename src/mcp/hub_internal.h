#pragma once
// Hub state shared by hub.cpp (server lifecycle) and hub_tools.cpp (snapshots, calls).
#include "mcp/client.h"
#include "mcp/hub.h"
#include "zc/mcp_server.h"
#include <windows.h>

struct HubServer {
    bool used;
    bool local;
    char name[64];
    const McpServerCore* core;          // local
    McpServerConf conf;                 // configured
    char cwd[1024];
    u8 status;                          // McpStatus
    char message[512];
    char protocol[16];
    McpClient* client;                  // READY: the hub's reference
    McpToolList tools;                  // last tools/list
    u32 gen;                            // bumps per start: stale callbacks / workers are ignored
    HANDLE thread;                      // worker
    HANDLE wake;                        // auto-reset: refetch / stop
    volatile bool stop;                 // worker: leave (also cancels a start in progress)
    volatile LONG refetch;
};

struct HubSnap {
    McpToolSnapshot pub;                // what callers see (first member)
    volatile LONG refs;
    McpHubTool* tools;
    ToolSpec* specs;
    char* strings;
};

struct Hub {
    SRWLOCK lock;                       // everything below
    bool ready;
    HubServer servers[MCP_HUB_MAX_SERVERS];
    HubSnap* snap;
    volatile LONG version;
    char** roots;
    u32 root_count;
    void (*listener)(void* user);
    void* listener_user;
};

extern Hub g_hub;

// hub_tools.cpp. Rebuild from the servers' tool lists; call with the lock held exclusively.
void hub_rebuild_locked();
// True when a configured server named `name` would put its tools in the namespace of one of our in-process servers
// (the reserved "ade" / "peregrine", or any registered local server): its tool names would start with
// "mcp__<that name>__" (ASCII case-insensitive, after sanitizing), so permission rules written for our tools
// ("allow mcp__ade__browser_*", glob matching ignores case) would match them. Lock held (shared is enough).
bool hub_name_reserved_locked(const char* name);
void hub_snap_release(HubSnap* s);
void hub_notify();      // version bump + listener (call without the lock)
