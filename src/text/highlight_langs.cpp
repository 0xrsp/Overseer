// Highlighter language table (text/highlight_internal.h): one row per language. Lists are space-separated.
#include "text/highlight_internal.h"
#include <string.h>

static const char C_KW[] =
    "auto break case char const continue default do double else enum extern float for goto if inline int long register "
    "restrict return short signed sizeof static struct switch typedef union unsigned void volatile while alignas alignof "
    "and asm catch class co_await co_return co_yield concept consteval constexpr constinit const_cast decltype delete "
    "dynamic_cast explicit export friend mutable namespace new noexcept not operator or override final private protected "
    "public reinterpret_cast requires static_assert static_cast template this thread_local throw try typeid typename using "
    "virtual xor _Bool _Static_assert";
static const char C_TYPES[] =
    "bool size_t ssize_t int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t uintptr_t intptr_t ptrdiff_t "
    "wchar_t char8_t char16_t char32_t FILE std string string_view vector u8 u16 u32 u64 i8 i16 i32 i64 f32 f64 HANDLE "
    "DWORD BOOL HRESULT";
static const char C_CONSTS[] = "NULL true false nullptr TRUE FALSE";

static const char PY_KW[] =
    "and as assert async await break class continue def del elif else except finally for from global if import in is "
    "lambda nonlocal not or pass raise return try while with yield match case";
static const char PY_TYPES[] = "int float str bytes bool list dict set tuple object type complex frozenset bytearray";
static const char PY_CONSTS[] = "True False None self cls";

static const char JS_KW[] =
    "async await break case catch class const continue debugger default delete do else export extends finally for from "
    "function if import in instanceof let new of return static super switch this throw try typeof var void while with yield "
    "get set";
static const char TS_KW[] =
    "async await break case catch class const continue debugger default delete do else export extends finally for from "
    "function if import in instanceof let new of return static super switch this throw try typeof var void while with yield "
    "get set abstract as declare enum implements interface keyof namespace private protected public readonly type infer is "
    "satisfies";
static const char JS_TYPES[] = "string number boolean any unknown never object symbol bigint Promise Array Record Map Set";
static const char JS_CONSTS[] = "true false null undefined NaN Infinity";

static const char JSON_CONSTS[] = "true false null";

static const char SH_KW[] =
    "if then else elif fi case esac for while until do done in function select return local export readonly declare unset "
    "shift break continue";
static const char SH_TYPES[] = "echo cd printf read source alias exit set test eval exec trap pwd cat grep sed awk sudo";
static const char SH_CONSTS[] = "true false";

static const char PS_KW[] =
    "begin break catch class continue data define do dynamicparam else elseif end enum exit filter finally for foreach from "
    "function hidden if in param process return static switch throw trap try until using var while";
static const char PS_TYPES[] = "string int bool array hashtable object void pscustomobject switch datetime";

static const char RS_KW[] =
    "as async await break const continue crate dyn else enum extern fn for if impl in let loop match mod move mut pub ref "
    "return static struct super trait type unsafe use where while";
static const char RS_TYPES[] =
    "i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize f32 f64 bool char str String Vec Option Result Box Rc Arc HashMap Self";
static const char RS_CONSTS[] = "true false None Some Ok Err self";

static const char GO_KW[] =
    "break case chan const continue default defer else fallthrough for func go goto if import interface map package range "
    "return select struct switch type var";
static const char GO_TYPES[] =
    "bool byte complex64 complex128 error float32 float64 int int8 int16 int32 int64 rune string uint uint8 uint16 uint32 "
    "uint64 uintptr any";
static const char GO_CONSTS[] = "true false nil iota";

static const char JAVA_KW[] =
    "abstract assert break case catch class const continue default do else enum extends final finally for goto if implements "
    "import instanceof interface native new package private protected public return static strictfp super switch "
    "synchronized this throw throws transient try volatile while var record yield sealed permits";
static const char JAVA_TYPES[] = "boolean byte char double float int long short void String Object Integer List Map";

static const char CS_KW[] =
    "abstract as base break case catch checked class const continue default delegate do else enum event explicit extern "
    "finally fixed for foreach goto if implicit in interface internal is lock namespace new operator out override params "
    "private protected public readonly ref return sealed sizeof stackalloc static struct switch this throw try typeof "
    "unchecked unsafe using virtual volatile while async await var get set init record yield when where";
static const char CS_TYPES[] =
    "bool byte char decimal double float int long object sbyte short string uint ulong ushort void dynamic nint nuint";
static const char NULL_CONSTS[] = "true false null";

static const char CSS_KW[] = "important inherit initial unset none auto";

static const char SQL_KW[] =
    "select from where and or not insert into values update set delete create table drop alter add column index view join "
    "inner left right outer full on as group by order having limit offset union all distinct case when then else end is "
    "like in between exists primary key foreign references default unique check constraint begin commit rollback "
    "transaction with returning asc desc if replace cross natural";
static const char SQL_TYPES[] =
    "int integer bigint smallint text varchar char boolean bool date time timestamp real float double numeric decimal blob "
    "serial uuid json jsonb";

static const char CFG_CONSTS[] = "true false null yes no on off";

static const HlLangDef LANGS[] = {
    { HL_C, HM_CODE, HF_SLASH_COMMENT | HF_PREPROC | HF_SINGLE_QUOTE | HF_UPPER_TYPE, "C++",
      "c cpp c++ cc cxx h hpp hh hxx objc objective-c cuda", C_KW, C_TYPES, C_CONSTS },
    { HL_PYTHON, HM_CODE, HF_HASH_COMMENT | HF_TRIPLE | HF_SINGLE_QUOTE | HF_AT_META | HF_UPPER_TYPE | HF_STR_PREFIX,
      "Python", "python py py3 python3 pyw gyp", PY_KW, PY_TYPES, PY_CONSTS },
    { HL_JS, HM_CODE, HF_SLASH_COMMENT | HF_SINGLE_QUOTE | HF_BACKTICK | HF_DOLLAR_IDENT | HF_AT_META | HF_UPPER_TYPE,
      "JavaScript", "js javascript jsx mjs cjs node", JS_KW, JS_TYPES, JS_CONSTS },
    { HL_TS, HM_CODE, HF_SLASH_COMMENT | HF_SINGLE_QUOTE | HF_BACKTICK | HF_DOLLAR_IDENT | HF_AT_META | HF_UPPER_TYPE,
      "TypeScript", "ts typescript tsx mts cts", TS_KW, JS_TYPES, JS_CONSTS },
    { HL_JSON, HM_CODE, HF_SLASH_COMMENT | HF_JSON_KEYS, "JSON", "json jsonc json5 jsonl ndjson geojson", "", "", JSON_CONSTS },
    { HL_BASH, HM_CODE, HF_HASH_COMMENT | HF_SINGLE_QUOTE | HF_DOLLAR_VAR | HF_DASH_IDENT, "Bash",
      "bash sh shell zsh console shellsession ksh fish", SH_KW, SH_TYPES, SH_CONSTS },
    { HL_POWERSHELL, HM_CODE,
      HF_HASH_COMMENT | HF_PS_BLOCK | HF_SINGLE_QUOTE | HF_DOLLAR_VAR | HF_DASH_IDENT | HF_DASH_PARAM | HF_NOCASE,
      "PowerShell", "powershell ps ps1 psm1 psd1 pwsh posh", PS_KW, PS_TYPES, "" },
    { HL_RUST, HM_CODE, HF_SLASH_COMMENT | HF_LIFETIME | HF_UPPER_TYPE | HF_STR_PREFIX, "Rust", "rust rs", RS_KW, RS_TYPES,
      RS_CONSTS },
    { HL_GO, HM_CODE, HF_SLASH_COMMENT | HF_SINGLE_QUOTE | HF_BACKTICK, "Go", "go golang", GO_KW, GO_TYPES, GO_CONSTS },
    { HL_JAVA, HM_CODE, HF_SLASH_COMMENT | HF_SINGLE_QUOTE | HF_DOLLAR_IDENT | HF_AT_META | HF_UPPER_TYPE, "Java",
      "java kotlin kt kts scala groovy", JAVA_KW, JAVA_TYPES, NULL_CONSTS },
    { HL_CSHARP, HM_CODE, HF_SLASH_COMMENT | HF_SINGLE_QUOTE | HF_VERBATIM | HF_UPPER_TYPE | HF_PREPROC, "C#",
      "cs csharp c# fs fsharp", CS_KW, CS_TYPES, NULL_CONSTS },
    { HL_HTML, HM_MARKUP, 0, "HTML", "html htm xhtml xml svg xaml plist vue svelte rss atom", "", "", "" },
    { HL_CSS, HM_CODE, HF_SLASH_COMMENT | HF_SINGLE_QUOTE | HF_DASH_IDENT | HF_CSS, "CSS", "css scss sass less", CSS_KW, "",
      "" },
    { HL_YAML, HM_CONFIG, HF_HASH_COMMENT, "YAML", "yaml yml", "", "", CFG_CONSTS },
    { HL_TOML, HM_CONFIG, HF_HASH_COMMENT, "TOML", "toml", "", "", CFG_CONSTS },
    { HL_INI, HM_CONFIG, HF_HASH_COMMENT, "INI", "ini cfg conf properties editorconfig gitconfig env dotenv", "", "",
      CFG_CONSTS },
    { HL_DIFF, HM_DIFF, 0, "Diff", "diff patch udiff", "", "", "" },
    { HL_SQL, HM_CODE, HF_DASH_COMMENT | HF_SLASH_COMMENT | HF_SINGLE_QUOTE | HF_NOCASE, "SQL",
      "sql sqlite mysql postgres postgresql psql plsql tsql", SQL_KW, SQL_TYPES, NULL_CONSTS },
    { HL_MARKDOWN, HM_MARKDOWN, 0, "Markdown", "markdown md mdx", "", "", "" },
};

const HlLangDef* hl_lang_def(u8 lang) {
    for (const HlLangDef& d : LANGS)
        if (d.lang == lang) return &d;
    return nullptr;
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

bool hl_in_list(const char* list, const char* w, u32 n, bool nocase) {
    if (!n || !list) return false;
    for (const char* p = list; *p;) {
        const char* e = p;
        while (*e && *e != ' ') ++e;
        if ((u32)(e - p) == n) {
            u32 k = 0;
            if (nocase)
                while (k < n && lower(p[k]) == lower(w[k])) ++k;
            else
                while (k < n && p[k] == w[k]) ++k;
            if (k == n) return true;
        }
        p = *e ? e + 1 : e;
    }
    return false;
}

u8 hl_lang_from_name(const char* name, u32 len) {
    char buf[32];
    if (!name || !len || len >= sizeof(buf)) return HL_NONE;
    u32 b = 0;
    for (u32 i = 0; i < len; ++i)       // "file.py" / "{.python}" -> the part after the last '.'
        if (name[i] == '.') b = i + 1;
    u32 n = 0;
    for (u32 i = b; i < len; ++i) {
        const char c = lower(name[i]);
        if (c == '{' || c == '}' || c == ' ') continue;
        buf[n++] = c;
    }
    if (!n) return HL_NONE;
    for (const HlLangDef& d : LANGS)
        if (hl_in_list(d.aliases, buf, n, false)) return d.lang;
    return HL_NONE;
}

const char* hl_lang_name(u8 lang) {
    const HlLangDef* d = hl_lang_def(lang);
    return d ? d->display : "";
}

bool hl_push(Vec<HlSpan>* out, u32 start, u32 len, u8 cls) {
    if (!len || cls == HL_TEXT) return true;
    if (out->count) {
        HlSpan* l = &out->data[out->count - 1];
        if (l->cls == cls && l->start + l->len == start) {
            l->len += len;
            return true;
        }
    }
    return vec_push(out, HlSpan{ start, len, cls });
}

bool hl_tokenize(u8 lang, const char* text, u32 len, Vec<HlSpan>* out) {
    const HlLangDef* d = hl_lang_def(lang);
    if (!d || !text) return true;
    switch (d->mode) {
        case HM_MARKUP: return hl_markup(text, len, out);
        case HM_CONFIG: return hl_config(d, text, len, out);
        case HM_DIFF: return hl_diff(text, len, out);
        case HM_MARKDOWN: return hl_markdown(text, len, out);
        default: return hl_code(d, text, len, out);
    }
}
