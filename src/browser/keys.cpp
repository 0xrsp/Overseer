// Key names → CDP key events (keys.h).
#include "browser/keys.h"
#include "core/json.h"
#include "core/str.h"
#include <string.h>

namespace {
struct NamedKey {
    const char* name;           // as typed by the model (case-insensitive)
    const char* key;
    const char* code;
    u8 vk;
    const char* text;
};
struct PunctKey {
    char plain, shifted;
    const char* code;
    u8 vk;
};
}  // namespace

static const NamedKey NAMED[] = {
    { "Enter", "Enter", "Enter", 13, "\r" },          { "Return", "Enter", "Enter", 13, "\r" },
    { "Tab", "Tab", "Tab", 9, "" },                   { "Escape", "Escape", "Escape", 27, "" },
    { "Esc", "Escape", "Escape", 27, "" },            { "Backspace", "Backspace", "Backspace", 8, "" },
    { "Delete", "Delete", "Delete", 46, "" },         { "Del", "Delete", "Delete", 46, "" },
    { "Space", " ", "Space", 32, " " },               { "Insert", "Insert", "Insert", 45, "" },
    { "ArrowUp", "ArrowUp", "ArrowUp", 38, "" },      { "Up", "ArrowUp", "ArrowUp", 38, "" },
    { "ArrowDown", "ArrowDown", "ArrowDown", 40, "" }, { "Down", "ArrowDown", "ArrowDown", 40, "" },
    { "ArrowLeft", "ArrowLeft", "ArrowLeft", 37, "" }, { "Left", "ArrowLeft", "ArrowLeft", 37, "" },
    { "ArrowRight", "ArrowRight", "ArrowRight", 39, "" }, { "Right", "ArrowRight", "ArrowRight", 39, "" },
    { "Home", "Home", "Home", 36, "" },               { "End", "End", "End", 35, "" },
    { "PageUp", "PageUp", "PageUp", 33, "" },         { "PageDown", "PageDown", "PageDown", 34, "" },
    { "ContextMenu", "ContextMenu", "ContextMenu", 93, "" },
    { "Shift", "Shift", "ShiftLeft", 16, "" },        { "Control", "Control", "ControlLeft", 17, "" },
    { "Ctrl", "Control", "ControlLeft", 17, "" },     { "Alt", "Alt", "AltLeft", 18, "" },
    { "Meta", "Meta", "MetaLeft", 91, "" },
};

static const PunctKey PUNCT[] = {
    { ';', ':', "Semicolon", 186 },   { '=', '+', "Equal", 187 },      { ',', '<', "Comma", 188 },
    { '-', '_', "Minus", 189 },       { '.', '>', "Period", 190 },     { '/', '?', "Slash", 191 },
    { '`', '~', "Backquote", 192 },   { '[', '{', "BracketLeft", 219 }, { '\\', '|', "Backslash", 220 },
    { ']', '}', "BracketRight", 221 }, { '\'', '"', "Quote", 222 },
};

static const char SHIFTED_DIGITS[] = ")!@#$%^&*(";

static bool tok_ieq(const char* s, u32 n, const char* word) {
    const size_t wn = strlen(word);
    if (wn != n) return false;
    for (u32 i = 0; i < n; ++i) {
        char a = s[i], b = word[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return false;
    }
    return true;
}

static u8 modifier_bit(const char* s, u32 n) {
    if (tok_ieq(s, n, "Ctrl") || tok_ieq(s, n, "Control")) return CDP_MOD_CTRL;
    if (tok_ieq(s, n, "Shift")) return CDP_MOD_SHIFT;
    if (tok_ieq(s, n, "Alt") || tok_ieq(s, n, "Option")) return CDP_MOD_ALT;
    if (tok_ieq(s, n, "Meta") || tok_ieq(s, n, "Cmd") || tok_ieq(s, n, "Command") || tok_ieq(s, n, "Win")) return CDP_MOD_META;
    return 0;
}

static void set(CdpKey* k, const char* key, const char* code, u32 vk, const char* text) {
    str_copy(k->key, sizeof(k->key), key);
    str_copy(k->code, sizeof(k->code), code);
    str_copy(k->text, sizeof(k->text), text);
    k->key_code = vk;
}

static u32 utf8_len(u8 c) { return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0; }

static bool key_from_token(const char* s, u32 n, CdpKey* k) {
    for (const NamedKey& nk : NAMED)
        if (tok_ieq(s, n, nk.name)) {
            set(k, nk.key, nk.code, nk.vk, nk.text);
            return true;
        }
    const bool shift = (k->modifiers & CDP_MOD_SHIFT) != 0;
    if (n >= 2 && n <= 3 && (s[0] == 'F' || s[0] == 'f') && s[1] >= '1' && s[1] <= '9') {
        u32 f = (u32)(s[1] - '0');
        if (n == 3) {
            if (s[2] < '0' || s[2] > '9') return false;
            f = f * 10 + (u32)(s[2] - '0');
        }
        if (f < 1 || f > 24) return false;
        char name[4] = { 'F', s[1], n == 3 ? s[2] : '\0', '\0' };
        set(k, name, name, 111 + f, "");
        return true;
    }
    if (n == 1) {
        const char c = s[0];
        char ch[2] = { c, 0 }, code[16];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
            const char up = (char)(c >= 'a' ? c - 32 : c);
            if (shift && c >= 'a') ch[0] = up;
            else if (!shift && (k->modifiers & (CDP_MOD_CTRL | CDP_MOD_ALT | CDP_MOD_META))) ch[0] = (char)(up + 32);   // Ctrl+A = "a"
            const char code_s[] = { 'K', 'e', 'y', up, 0 };
            set(k, ch, code_s, (u8)up, ch);
            return true;
        }
        if (c >= '0' && c <= '9') {
            if (shift) ch[0] = SHIFTED_DIGITS[c - '0'];
            const char code_s[] = { 'D', 'i', 'g', 'i', 't', c, 0 };
            set(k, ch, code_s, (u8)c, ch);
            return true;
        }
        for (u32 i = 0; i < 10; ++i)
            if (c == SHIFTED_DIGITS[i]) {
                const char code_s[] = { 'D', 'i', 'g', 'i', 't', (char)('0' + i), 0 };
                set(k, ch, code_s, (u8)('0' + i), ch);
                return true;
            }
        for (const PunctKey& p : PUNCT)
            if (c == p.plain || c == p.shifted) {
                if (shift && c == p.plain) ch[0] = p.shifted;
                str_copy(code, sizeof(code), p.code);
                set(k, ch, code, p.vk, ch);
                return true;
            }
        if (c == ' ') {
            set(k, " ", "Space", 32, " ");
            return true;
        }
        if ((u8)c < 0x20 || c == 0x7F) return false;
    }
    // Any other single code point: typed as itself (no code / key code).
    const u32 cl = n ? utf8_len((u8)s[0]) : 0;
    if (cl < 2 || cl != n || n >= sizeof(k->text)) return false;
    for (u32 i = 1; i < n; ++i)
        if (((u8)s[i] & 0xC0) != 0x80) return false;
    char ch[8] = {};
    memcpy(ch, s, n);
    set(k, ch, "", 0, ch);
    return true;
}

bool cdp_key_parse(const char* combo, CdpKey* out) {
    *out = {};
    if (!combo || !*combo) return false;
    const u32 len = (u32)strlen(combo);
    if (len > 64) return false;
    u32 i = 0;
    while (i < len) {
        // One token: "+" itself when it starts with '+', else up to the next '+'.
        u32 j = i;
        if (combo[j] == '+') ++j;
        else
            while (j < len && combo[j] != '+') ++j;
        u32 a = i, b = j;
        while (b - a > 1 && combo[a] == ' ') ++a;
        while (b - a > 1 && combo[b - 1] == ' ') --b;
        const bool last = j >= len;
        if (!last) {
            ++j;                                // the separator
            if (j >= len) return false;         // "Ctrl+" has no key
        }
        if (last) {
            if (!key_from_token(combo + a, b - a, out)) return false;
            if (out->modifiers & (CDP_MOD_CTRL | CDP_MOD_ALT | CDP_MOD_META)) out->text[0] = 0;
            return true;
        }
        const u8 bit = modifier_bit(combo + a, b - a);
        if (!bit) return false;
        out->modifiers |= bit;
        i = j;
    }
    return false;
}

void cdp_key_event_params(const CdpKey* k, bool down, Vec<char>* out) {
    out->count = 0;
    JsonWriter w;
    jw_init(&w, out);
    jw_obj_begin(&w);
    jw_key(&w, "type");
    jw_str(&w, !down ? "keyUp" : k->text[0] ? "keyDown" : "rawKeyDown");
    jw_key(&w, "modifiers");
    jw_u64(&w, k->modifiers);
    jw_key(&w, "windowsVirtualKeyCode");
    jw_u64(&w, k->key_code);
    jw_key(&w, "nativeVirtualKeyCode");
    jw_u64(&w, k->key_code);
    jw_key(&w, "key");
    jw_str(&w, k->key);
    jw_key(&w, "code");
    jw_str(&w, k->code);
    if (down && k->text[0]) {
        jw_key(&w, "text");
        jw_str(&w, k->text);
        jw_key(&w, "unmodifiedText");
        jw_str(&w, k->text);
    }
    jw_obj_end(&w);
    if (vec_reserve(out, out->count + 1)) out->data[out->count] = 0;
}
