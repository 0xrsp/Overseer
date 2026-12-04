#pragma once
// HTML → markdown for web_fetch (pure, no Win32). Tolerant of tag soup: unclosed / stray tags, unquoted attributes,
// comments, CDATA, numeric and named entities. Bounded: element depth, attribute count, output size.
//
// Kept: <title> (top heading), headings, paragraphs, line breaks, links [text](abs url) (relative URLs resolved
// against the page URL or <base href>), images ![alt](src), nested lists, blockquotes, pre (fenced, language from
// class="language-x" / "lang-x"), inline code, emphasis / strong / strikethrough, tables (pipe tables; nested and
// single-column tables are flattened), definition lists, horizontal rules.
// Dropped: head (except the title), script, style, noscript, svg, math, template, iframe, object, canvas, form
// controls, buttons, nav, footer, hidden elements (hidden, aria-hidden="true", role="navigation", display:none).
// When the page has a <main> (or role="main"), or else exactly one <article>, only that part is converted.
#include "core/vec.h"

constexpr u32 HTML_MAX_ATTRS = 32;
constexpr u32 HTML_MAX_DEPTH = 256;

// ---- tokenizer ----

enum HtmlTokKind : u8 {
    HTOK_EOF,
    HTOK_TEXT,          // text: raw bytes (entities not decoded; `literal` for CDATA / raw-text elements)
    HTOK_START,         // name: tag name as written (compare case-insensitively)
    HTOK_END,
};

struct HtmlAttr {
    const char* name;
    u32 name_len;
    const char* value;  // raw (entities not decoded); "" when the attribute has no value
    u32 value_len;
};

struct HtmlTok {
    u8 kind;
    bool self_closing;  // <br/>
    bool literal;       // TEXT from CDATA or a raw-text element (script, style, textarea, title, ...)
    const char* text;   // TEXT: bytes; START / END: tag name
    u32 len;
    HtmlAttr attrs[HTML_MAX_ATTRS];
    u32 attr_count;     // extra attributes past HTML_MAX_ATTRS are skipped
};

struct HtmlLexer {
    const char* s;
    u32 len, pos;
    char raw_tag[16];   // inside a raw-text element: its lowercase name (text runs until "</name")
};

void html_lex_init(HtmlLexer* lx, const char* s, u32 len);
// Next token (comments, doctypes and processing instructions are skipped). False at the end (kind = HTOK_EOF).
bool html_lex_next(HtmlLexer* lx, HtmlTok* t);
// Attribute value (raw) by case-insensitive name; null when absent.
const char* html_attr(const HtmlTok* t, const char* name, u32* len);
bool html_name_is(const char* s, u32 len, const char* lower_name);

// ---- entities / URLs ----

// Appends `s` with character references decoded (named, &#123;, &#x1F600;). Invalid code points become U+FFFD,
// unknown names stay literal.
void html_decode_append(Vec<char>* out, const char* s, u32 len);
// Resolves a URL reference against an absolute base URL (RFC 3986 §5.2, dot segments removed). References with a
// scheme are returned as they are; a null / non-absolute base keeps the reference unchanged. Appends to out
// (not NUL-terminated).
void html_resolve_url(const char* base, const char* ref, u32 ref_len, Vec<char>* out);

// ---- conversion ----

struct Html2MdOpts {
    const char* base_url;   // page URL for resolving links / images; may be null
    u32 max_out;            // output bytes (0 = 8 MiB); the output is cut at a line boundary past this
    bool whole_page;        // convert everything, not only <main> / the single <article>
};

// Converts `len` bytes of HTML. `out` receives the markdown (replaced, NUL-terminated, count excludes the NUL).
// Returns false only when out of memory.
bool html_to_markdown(const char* html, u32 len, const Html2MdOpts* opts, Vec<char>* out);
