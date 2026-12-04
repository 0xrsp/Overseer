// Character references (html2md.h): the common named entities, decimal and hex numeric references.
#include "core/json.h"
#include "core/str.h"
#include "text/html2md.h"
#include <string.h>

namespace {
struct Entity {
    const char* name;
    u32 cp;
};

const Entity ENTITIES[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", ' ' },
    { "copy", 0xA9 }, { "reg", 0xAE }, { "trade", 0x2122 }, { "hellip", 0x2026 }, { "mdash", 0x2014 },
    { "ndash", 0x2013 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "sbquo", 0x201A }, { "ldquo", 0x201C },
    { "rdquo", 0x201D }, { "bdquo", 0x201E }, { "laquo", 0xAB }, { "raquo", 0xBB }, { "lsaquo", 0x2039 },
    { "rsaquo", 0x203A }, { "bull", 0x2022 }, { "middot", 0xB7 }, { "times", 0xD7 }, { "divide", 0xF7 },
    { "deg", 0xB0 }, { "plusmn", 0xB1 }, { "para", 0xB6 }, { "sect", 0xA7 }, { "cent", 0xA2 }, { "pound", 0xA3 },
    { "euro", 0x20AC }, { "yen", 0xA5 }, { "curren", 0xA4 }, { "frac12", 0xBD }, { "frac14", 0xBC },
    { "frac34", 0xBE }, { "sup1", 0xB9 }, { "sup2", 0xB2 }, { "sup3", 0xB3 }, { "micro", 0xB5 }, { "iexcl", 0xA1 },
    { "iquest", 0xBF }, { "shy", 0xAD }, { "macr", 0xAF }, { "acute", 0xB4 }, { "cedil", 0xB8 }, { "ordf", 0xAA },
    { "ordm", 0xBA }, { "not", 0xAC }, { "brvbar", 0xA6 }, { "uml", 0xA8 }, { "dagger", 0x2020 },
    { "Dagger", 0x2021 }, { "permil", 0x2030 }, { "prime", 0x2032 }, { "Prime", 0x2033 }, { "larr", 0x2190 },
    { "uarr", 0x2191 }, { "rarr", 0x2192 }, { "darr", 0x2193 }, { "harr", 0x2194 }, { "lArr", 0x21D0 },
    { "rArr", 0x21D2 }, { "hArr", 0x21D4 }, { "le", 0x2264 }, { "ge", 0x2265 }, { "ne", 0x2260 },
    { "asymp", 0x2248 }, { "equiv", 0x2261 }, { "infin", 0x221E }, { "minus", 0x2212 }, { "sum", 0x2211 },
    { "prod", 0x220F }, { "radic", 0x221A }, { "part", 0x2202 }, { "nabla", 0x2207 }, { "isin", 0x2208 },
    { "notin", 0x2209 }, { "forall", 0x2200 }, { "exist", 0x2203 }, { "empty", 0x2205 }, { "and", 0x2227 },
    { "or", 0x2228 }, { "cap", 0x2229 }, { "cup", 0x222A }, { "int", 0x222B }, { "sub", 0x2282 }, { "sup", 0x2283 },
    { "lowast", 0x2217 }, { "sdot", 0x22C5 }, { "loz", 0x25CA }, { "spades", 0x2660 }, { "clubs", 0x2663 },
    { "hearts", 0x2665 }, { "diams", 0x2666 }, { "check", 0x2713 }, { "zwj", 0x200D }, { "zwnj", 0x200C },
    { "lrm", 0x200E }, { "rlm", 0x200F }, { "thinsp", 0x2009 }, { "ensp", 0x2002 }, { "emsp", 0x2003 },
    { "oline", 0x203E }, { "frasl", 0x2044 }, { "circ", 0x2C6 }, { "tilde", 0x2DC },
    { "Agrave", 0xC0 }, { "Aacute", 0xC1 }, { "Acirc", 0xC2 }, { "Atilde", 0xC3 }, { "Auml", 0xC4 }, { "Aring", 0xC5 },
    { "AElig", 0xC6 }, { "Ccedil", 0xC7 }, { "Egrave", 0xC8 }, { "Eacute", 0xC9 }, { "Ecirc", 0xCA }, { "Euml", 0xCB },
    { "Igrave", 0xCC }, { "Iacute", 0xCD }, { "Icirc", 0xCE }, { "Iuml", 0xCF }, { "ETH", 0xD0 }, { "Ntilde", 0xD1 },
    { "Ograve", 0xD2 }, { "Oacute", 0xD3 }, { "Ocirc", 0xD4 }, { "Otilde", 0xD5 }, { "Ouml", 0xD6 }, { "Oslash", 0xD8 },
    { "Ugrave", 0xD9 }, { "Uacute", 0xDA }, { "Ucirc", 0xDB }, { "Uuml", 0xDC }, { "Yacute", 0xDD }, { "THORN", 0xDE },
    { "szlig", 0xDF }, { "agrave", 0xE0 }, { "aacute", 0xE1 }, { "acirc", 0xE2 }, { "atilde", 0xE3 }, { "auml", 0xE4 },
    { "aring", 0xE5 }, { "aelig", 0xE6 }, { "ccedil", 0xE7 }, { "egrave", 0xE8 }, { "eacute", 0xE9 }, { "ecirc", 0xEA },
    { "euml", 0xEB }, { "igrave", 0xEC }, { "iacute", 0xED }, { "icirc", 0xEE }, { "iuml", 0xEF }, { "eth", 0xF0 },
    { "ntilde", 0xF1 }, { "ograve", 0xF2 }, { "oacute", 0xF3 }, { "ocirc", 0xF4 }, { "otilde", 0xF5 }, { "ouml", 0xF6 },
    { "oslash", 0xF8 }, { "ugrave", 0xF9 }, { "uacute", 0xFA }, { "ucirc", 0xFB }, { "uuml", 0xFC }, { "yacute", 0xFD },
    { "thorn", 0xFE }, { "yuml", 0xFF }, { "OElig", 0x152 }, { "oelig", 0x153 }, { "Scaron", 0x160 },
    { "scaron", 0x161 }, { "Yuml", 0x178 }, { "fnof", 0x192 },
    { "Alpha", 0x391 }, { "Beta", 0x392 }, { "Gamma", 0x393 }, { "Delta", 0x394 }, { "Theta", 0x398 },
    { "Lambda", 0x39B }, { "Pi", 0x3A0 }, { "Sigma", 0x3A3 }, { "Phi", 0x3A6 }, { "Psi", 0x3A8 }, { "Omega", 0x3A9 },
    { "alpha", 0x3B1 }, { "beta", 0x3B2 }, { "gamma", 0x3B3 }, { "delta", 0x3B4 }, { "epsilon", 0x3B5 },
    { "zeta", 0x3B6 }, { "eta", 0x3B7 }, { "theta", 0x3B8 }, { "iota", 0x3B9 }, { "kappa", 0x3BA },
    { "lambda", 0x3BB }, { "mu", 0x3BC }, { "nu", 0x3BD }, { "xi", 0x3BE }, { "omicron", 0x3BF }, { "pi", 0x3C0 },
    { "rho", 0x3C1 }, { "sigma", 0x3C3 }, { "tau", 0x3C4 }, { "upsilon", 0x3C5 }, { "phi", 0x3C6 },
    { "chi", 0x3C7 }, { "psi", 0x3C8 }, { "omega", 0x3C9 },
};

// Legacy names browsers also accept without the ';'.
const char* const NO_SEMI[] = { "amp", "lt", "gt", "quot", "nbsp", "copy", "reg" };

inline bool is_alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
inline int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
}  // namespace

static void put_cp(Vec<char>* out, u32 cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp >= 0x80 && cp < 0xA0) cp = 0xFFFD;      // C1 controls (Windows-1252 remapping not worth a table)
    char b[4];
    const u32 n = utf8_encode(cp, b);
    buf_append(out, b, n);
}

// Decodes one reference at s[0] == '&'. Returns the bytes consumed (0 = not a reference).
static u32 decode_ref(const char* s, u32 len, Vec<char>* out) {
    if (len < 2) return 0;
    if (s[1] == '#') {
        u32 i = 2;
        const bool hex = i < len && (s[i] == 'x' || s[i] == 'X');
        if (hex) ++i;
        const u32 start = i;
        u64 v = 0;
        for (; i < len; ++i) {
            const int d = hex ? hex_val(s[i]) : (s[i] >= '0' && s[i] <= '9' ? s[i] - '0' : -1);
            if (d < 0) break;
            if (v <= 0x10FFFF) v = v * (hex ? 16 : 10) + (u64)d;
        }
        if (i == start) return 0;
        if (i < len && s[i] == ';') ++i;
        put_cp(out, v > 0x10FFFF ? 0xFFFD : (u32)v);
        return i;
    }
    u32 n = 1;
    while (n < len && n < 33 && is_alnum(s[n])) ++n;
    const u32 name_len = n - 1;
    if (!name_len) return 0;
    const bool semi = n < len && s[n] == ';';
    for (const Entity& e : ENTITIES) {
        if (strlen(e.name) != name_len || memcmp(e.name, s + 1, name_len)) continue;
        if (!semi) {
            bool ok = false;
            for (const char* l : NO_SEMI) ok = ok || !strcmp(l, e.name);
            if (!ok) return 0;
        }
        put_cp(out, e.cp);
        return n + (semi ? 1 : 0);
    }
    if (!semi) {    // "&copy2": a legacy name followed by more alphanumerics
        for (const char* l : NO_SEMI) {
            const u32 ln = (u32)strlen(l);
            if (ln >= name_len || memcmp(l, s + 1, ln)) continue;
            for (const Entity& e : ENTITIES) {
                if (!strcmp(e.name, l)) {
                    put_cp(out, e.cp);
                    return 1 + ln;
                }
            }
        }
    }
    return 0;
}

void html_decode_append(Vec<char>* out, const char* s, u32 len) {
    u32 i = 0;
    while (i < len) {
        const char* amp = (const char*)memchr(s + i, '&', len - i);
        const u32 e = amp ? (u32)(amp - s) : len;
        buf_append(out, s + i, e - i);
        if (e == len) break;
        const u32 used = decode_ref(s + e, len - e, out);
        if (used) {
            i = e + used;
        } else {
            buf_append(out, "&", 1);
            i = e + 1;
        }
    }
}
