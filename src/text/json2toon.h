#pragma once
// JSON -> TOON (Token-Oriented Object Notation) encoder with a savings gate. Pure (no Win32).
#include "zc/vec.h"

// Encodes valid JSON into TOON (2-space indent, tabular arrays of uniform primitive-valued objects,
// inline primitive arrays, YAML-style list items for mixed/nested arrays). False on parse error / OOM.
bool json_to_toon(const char* json, u32 len, Vec<char>* out);

// Savings gate: if `text` looks like JSON (starts with '{' or '[' after whitespace), parses cleanly,
// and len >= min_bytes:
// - emits TOON into `out` (NUL-terminated, count = byte len) if TOON is at least 15% smaller than minified JSON;
// - else emits minified JSON into `out` if minified JSON is smaller than `text` (e.g., pretty-printed JSON);
// - returns true iff `out` was populated with a shorter representation.
bool json_to_toon_if_smaller(const char* text, u32 len, Vec<char>* out, u32 min_bytes = 256);
