#pragma once
// A tool result as the agent loop consumes it: text for the model, images, error flag. Produced from an MCP
// CallToolResult (client side) or filled directly by an in-process tool (server side, mcp/server.h).
#include "core/json.h"
#include "core/vec.h"

constexpr u32 MCP_RESULT_TEXT_MAX = 1024 * 1024;           // text beyond this is cut with a note
constexpr u32 MCP_RESULT_IMAGE_MAX = 16u * 1024 * 1024;    // base64 bytes per image; bigger ones are summarized
constexpr u32 MCP_RESULT_IMAGES = 8;

struct McpImage {
    Vec<char> b64;          // base64 (NUL-terminated)
    char mime[64];          // "image/png"
};

struct McpToolResult {
    Vec<char> text;         // NUL-terminated
    McpImage images[MCP_RESULT_IMAGES];
    u32 image_count;
    bool is_error;
};

void mcp_result_free(McpToolResult* r);
void mcp_result_text(McpToolResult* r, const char* s, u32 len);     // appends (bounded)
void mcp_result_printf(McpToolResult* r, const char* fmt, ...);
void mcp_result_error(McpToolResult* r, const char* fmt, ...);      // replaces the text, sets is_error
// Adds an image (base64 copied); false (summary text added instead) when full or too big.
bool mcp_result_image(McpToolResult* r, const char* b64, u32 len, const char* mime);

// CallToolResult object → result: text content joined, images kept, audio / resources / resource links summarized,
// structuredContent used as text when there is no text content, isError copied.
void mcp_result_from_json(const JsonDoc* d, u32 result, McpToolResult* out);
// Result → CallToolResult JSON object (server side).
void mcp_result_to_json(const McpToolResult* r, JsonWriter* w);
