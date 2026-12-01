// pinax_wasm.c - Pinax as a WebAssembly module (./nob wasm). Freestanding: no C library.
//
// The core needs five functions of the C library; they are here. The module `io` prints
// through the import env.pnx_write; `src/wasm/pinax.mjs` gives it and drives the exports below.
// Memory: the state's block and the text a page passes are taken from the module's memory,
// which grows on demand; a module serves one state at a time.

#include "host/pnx_calls.h"
#include "host/pinax_host.h" // pinax_host_register_math
#include "pinax.h"
#include "pinax_internal.h" // pnx_format_float
#include "pinax_lex.h"

#include <stddef.h>
#include <stdint.h>

#define WASM_IMPORT(name) __attribute__((import_module("env"), import_name(name)))
#define WASM_EXPORT(name) __attribute__((export_name(name)))

WASM_IMPORT("pnx_write") void pnx_write(int32_t stream, const void *bytes, size_t length);
WASM_IMPORT("pnx_trace") int32_t pnx_trace(uint32_t line, const void *word, size_t length);
WASM_IMPORT("pnx_diag") void pnx_diag(uint32_t line, uint32_t column, const void *message, size_t length);

// ---- the C library the core calls ------------------------------------------------------

void *memcpy(void *restrict to, const void *restrict from, size_t n) {
    unsigned char *t = to;
    const unsigned char *f = from;
    while (n--)
        *t++ = *f++;
    return to;
}

void *memmove(void *to, const void *from, size_t n) {
    unsigned char *t = to;
    const unsigned char *f = from;
    if (t < f) {
        while (n--)
            *t++ = *f++;
    } else {
        while (n--)
            t[n] = f[n];
    }
    return to;
}

void *memset(void *to, int byte, size_t n) {
    unsigned char *t = to;
    while (n--)
        *t++ = (unsigned char)byte;
    return to;
}

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    for (; n; --n, ++x, ++y) {
        if (*x != *y)
            return *x < *y ? -1 : 1;
    }
    return 0;
}

size_t strlen(const char *s) {
    const char *p = s;
    while (*p)
        ++p;
    return (size_t)(p - s);
}

void *memchr(const void *s, int byte, size_t n) {
    const unsigned char *p = s;
    for (; n; --n, ++p) {
        if (*p == (unsigned char)byte)
            return (void *)p;
    }
    return NULL;
}

int strncmp(const char *a, const char *b, size_t n) {
    for (; n; --n, ++a, ++b) {
        if (*a != *b || !*a)
            return (unsigned char)*a < (unsigned char)*b ? -1 : (unsigned char)*a > (unsigned char)*b;
    }
    return 0;
}

int strcmp(const char *a, const char *b) {
    return strncmp(a, b, SIZE_MAX);
}

// The compiler's helper for a 128-bit product (overflow checks of 64-bit multiplication call it
// on wasm32): the low 128 bits, the same for signed and unsigned operands.
__extension__ typedef unsigned __int128 u128;
static uint64_t mul_64x64_high(uint64_t a, uint64_t b) {
    const uint64_t al = (uint32_t)a, ah = a >> 32, bl = (uint32_t)b, bh = b >> 32;
    const uint64_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
    const uint64_t mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;
    return hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
}
u128 __multi3(u128 a, u128 b);
u128 __multi3(u128 a, u128 b) {
    const uint64_t al = (uint64_t)a, ah = (uint64_t)(a >> 64), bl = (uint64_t)b, bh = (uint64_t)(b >> 64);
    const uint64_t high = mul_64x64_high(al, bl) + al * bh + ah * bl;
    return (u128)high << 64 | (u128)(al * bl);
}

// ---- memory -------------------------------------------------------------------------------

extern unsigned char __heap_base;
static uintptr_t     heap_top;

// `bytes` from the end of what was handed out before, 16-byte aligned; 0 when memory cannot grow.
static void *take(size_t bytes) {
    if (!heap_top)
        heap_top = (uintptr_t)&__heap_base;
    const uintptr_t at = (heap_top + 15u) & ~(uintptr_t)15u, end = at + bytes;
    const uintptr_t have = __builtin_wasm_memory_size(0) * 65536u;
    if (end < at)
        return NULL;
    if (end > have && __builtin_wasm_memory_grow(0, (end - have + 65535u) / 65536u) == (size_t)-1)
        return NULL;
    heap_top = end;
    return (void *)at;
}

// ---- the module io ------------------------------------------------------------------------

static pinax_err io_print(pinax_call *call, void *user, const pinax_args *args) {
    (void)call;
    (void)user;
    pnx_write(1, args->s[0].ptr, args->s[0].len);
    return PINAX_OK;
}

static pinax_err io_println(pinax_call *call, void *user, const pinax_args *args) {
    (void)call;
    (void)user;
    pnx_write(1, args->s[0].ptr, args->s[0].len);
    pnx_write(1, "\n", 1);
    return PINAX_OK;
}

static pinax_err io_eprint(pinax_call *call, void *user, const pinax_args *args) {
    (void)call;
    (void)user;
    pnx_write(2, args->s[0].ptr, args->s[0].len);
    pnx_write(2, "\n", 1);
    return PINAX_OK;
}

static pinax_err io_flush(pinax_call *call, void *user, const pinax_args *args) { // nothing is held back here
    (void)call, (void)user, (void)args;
    return PINAX_OK;
}

static pinax_err io_no_input(pinax_call *call, void *user, const pinax_args *args) {
    (void)call;
    (void)user;
    (void)args;
    return PINAX_ERR_NOT_FOUND; // there is no standard input here: always at its end
}

static void diag(void *user, pinax_str file, uint32_t line, uint32_t column, pinax_str message) {
    (void)user;
    (void)file;
    pnx_diag(line, column, message.ptr, message.len);
}

// ---- what the page calls ------------------------------------------------------------------

static pinax_state *state;
static size_t       block_bytes;

// A place for `bytes` of text the page writes before a load (taken once for each size).
WASM_EXPORT("pnx_wasm_text") void *pnx_wasm_text(size_t bytes) {
    static unsigned char *text;
    static size_t         text_bytes;
    if (bytes > text_bytes) {
        text = take(bytes);
        text_bytes = text ? bytes : 0;
    }
    return text;
}

// pinax_set_trace: the page is told each line of a word about to run; it reads the locals with
// pnx_wasm_fault_local while it is told. Kept across opens (a session opens a state again).
static int trace_on;
static int trace_note(void *user, uint32_t line, pinax_str word) {
    (void)user;
    return pnx_trace(line, word.ptr, word.len);
}

// Goes on with a session line that stopped (pinax_eval answered PINAX_SUSPENDED); the same answers.
WASM_EXPORT("pnx_wasm_resume") int32_t pnx_wasm_resume(void) {
    return state ? pinax_resume(state, NULL) : PINAX_ERR_STATE;
}
WASM_EXPORT("pnx_wasm_trace") void pnx_wasm_trace(int32_t on) {
    trace_on = on != 0;
    if (state)
        pinax_set_trace(state, trace_on ? trace_note : NULL, NULL);
}

// Opens the state in a block of `bytes` (taken once; a later open reuses it when large enough)
// with the module io. Returns a pinax_err.
WASM_EXPORT("pnx_wasm_open") int32_t pnx_wasm_open(size_t bytes) {
    static void *block;
    if (state) {
        pinax_close(state);
        state = NULL;
    }
    if (bytes > block_bytes) {
        block = take(bytes);
        block_bytes = block ? bytes : 0;
    }
    if (!block)
        return PINAX_ERR_NO_ROOM;
    // the capacities pnx gives, so that a script reaches the same limits in both
    const pinax_config config = {.struct_size = sizeof config, .diag = diag, .region_bytes = 4u << 20,
                                 .int_slots = 65536, .str_slots = 16384, .host_slots = 256};
    pinax_err err = pinax_open((pinax_mem){block, block_bytes}, &config, &state);
    static const pinax_word_def words[] = {
        {"print", "(s str)", io_print, NULL, 0},
        {"println", "(s str)", io_println, NULL, 0},
        {"eprint", "(s str)", io_eprint, NULL, 0},
        {"read_line", "(gives line str or fail)", io_no_input, NULL, 0},
        {"read_line_into", "(buf buffer or fail)", io_no_input, NULL, 0},
        {"read_all", "(gives s str or fail)", io_no_input, NULL, 0},
        {"read", "(buf buffer gives n int or fail)", io_no_input, NULL, 0},
        {"flush", "()", io_flush, NULL, 0},
        {"eprintln", "(s str)", io_eprint, NULL, 0},
    };
    if (err == PINAX_OK)
        err = pinax_register(state, "io", words, sizeof words / sizeof words[0]);
    if (err == PINAX_OK) // exp, log, pow and the trigonometric functions: the small build (D0121)
        err = pinax_host_register_math(state);
    static pinax_err (*const more[])(pinax_state *) = {pinax_host_register_calls, pinax_host_register_math_more, pinax_host_register_date, // RFC-0060, 0061
                                                       pinax_host_register_utf8, pinax_host_register_rng,
                                                       pinax_host_register_txt};
    for (size_t k = 0; err == PINAX_OK && k < sizeof more / sizeof more[0]; ++k)
        err = more[k](state);
    if (err == PINAX_OK && trace_on)
        pinax_set_trace(state, trace_note, NULL);
    return err;
}

// Loads the source the page wrote at pnx_wasm_text(): `name` (NUL-terminated, in the same
// place after the source) is its module name, or none when `name` is 0. Returns a pinax_err;
// the code outside definitions has run when it is PINAX_OK.
WASM_EXPORT("pnx_wasm_load") int32_t pnx_wasm_load(const unsigned char *source, size_t length, const char *name) {
    if (!state)
        return PINAX_ERR_STATE;
    return pinax_load(state, name, (pinax_str){source, length}, PINAX_LOAD_CODE);
}

// The text of the last failure: its bytes at the returned place, its length from pnx_wasm_error_length().
WASM_EXPORT("pnx_wasm_error") const unsigned char *pnx_wasm_error(void) {
    return state ? pinax_error_text(state).ptr : NULL;
}
WASM_EXPORT("pnx_wasm_error_length") size_t pnx_wasm_error_length(void) {
    return state ? pinax_error_text(state).len : 0;
}

// After a load or a line that ended with a fault: local `index` of the word it happened in, as 32-bit words
// at the returned place: kind, the integer (low, high), then place and length of the name, the
// type and the str bytes or the error's name. 0 past the last (pinax_fault_local).
static const uint32_t *packed(pinax_str name, const pinax_value *value);

WASM_EXPORT("pnx_wasm_fault_local") const uint32_t *pnx_wasm_fault_local(uint32_t index) {
    pinax_str   name;
    pinax_value v;
    if (!state || pinax_fault_local(state, index, &name, &v) != PINAX_OK)
        return NULL;
    return packed(name, &v);
}

// After a fault: line `index` of the places of the failure (part 0) or the calls (1) that pnx shows (RFC-0061), NULL past
// the last; ended by a zero.
WASM_EXPORT("pnx_wasm_fault_call") const char *pnx_wasm_fault_call(uint32_t part, uint32_t index) {
    static char line[200];
    pinax_frame f;
    if (!state || !pnx_calls_shown(state, part, index, &f))
        return NULL;
    line[pnx_calls_line(line, sizeof line - 1, &f, (pinax_str){NULL, 0})] = 0;
    return line;
}

// A session (pinax_eval): the text the page wrote at pnx_wasm_text() runs as one line of it.
// Returns a pinax_err; PINAX_ERR_SYNTAX with an error text that begins "unfinished:" when the
// text ends inside a definition or a block.
WASM_EXPORT("pnx_wasm_eval") int32_t pnx_wasm_eval(const unsigned char *text, size_t length) {
    if (!state)
        return PINAX_ERR_STATE;
    return pinax_eval(state, (pinax_str){text, length});
}

// The session stack: pnx_wasm_eval_count() values, the deepest at index 0, each in the form of
// pnx_wasm_fault_local (no name).
WASM_EXPORT("pnx_wasm_eval_count") uint32_t pnx_wasm_eval_count(void) {
    return state ? pinax_eval_count(state) : 0;
}
WASM_EXPORT("pnx_wasm_eval_value") const uint32_t *pnx_wasm_eval_value(uint32_t index) {
    pinax_value v;
    if (!state || pinax_eval_value(state, index, &v) != PINAX_OK)
        return NULL;
    return packed((pinax_str){NULL, 0}, &v);
}
WASM_EXPORT("pnx_wasm_eval_clear") void pnx_wasm_eval_clear(void) {
    if (state)
        pinax_eval_clear(state);
}

// The definitions and blocks open at the end of the text the page wrote at pnx_wasm_text(), the
// outermost first, one a line ("def sq", "loop", "if"), at pnx_wasm_blocks_text(): the playground
// shows them while it gathers lines. Returns how many are open, or -1 for text that is not Pinax.
// pnx_wasm_blocks_closed() says whether the text's last token is the `end` that closed its
// outermost one: 1, or 2 when that was a `do` block (a value, which a word after it may take).
static char     blocks_text[1024];
static uint32_t blocks_length, blocks_closed;

static void blocks_put(const char *bytes, size_t n) {
    for (size_t k = 0; k < n && blocks_length < sizeof blocks_text; ++k)
        blocks_text[blocks_length++] = bytes[k];
}

WASM_EXPORT("pnx_wasm_blocks") int32_t pnx_wasm_blocks(const unsigned char *text, size_t length) {
    enum { MAX_OPEN = 64 };
    struct { pnx_word_id kind; uint32_t start, length; } open[MAX_OPEN];
    uint32_t   depth = 0, parens = 0;
    bool       named = false; // the token before was def, test or record: this one is its name
    bool       await_do = false; // a def or test is open and its body's do has not come: that do opens nothing
    bool       skip_end = false; // inside forward, extern or type NAME proc: their end closes nothing
    int        decl = 0, type_state = 0;
    pnx_word_id closed = PNX_KW_NONE;
    pnx_lexer  lx;
    pnx_token  t;
    pnx_lex_init(&lx, text, length);
    blocks_length = 0;
    blocks_closed = 0;
    for (;;) {
        if (!pnx_lex_next(&lx, &t))
            return -1;
        if (t.kind == PNX_T_END)
            break;
        closed = PNX_KW_NONE;
        if (named) {
            named = false;
            if (t.kind == PNX_T_NAME && depth <= MAX_OPEN) {
                open[depth - 1].start = t.start;
                open[depth - 1].length = t.length;
            }
        }
        if (t.kind == PNX_T_LPAREN)
            ++parens;
        else if (t.kind == PNX_T_RPAREN && parens)
            --parens;
        if (decl == 1) { // forward NAME ... end opens nothing; forward list|array|pool NAME is a declaration
            decl = 0;
            if (t.kind == PNX_T_NAME)
                skip_end = true;
        }
        if (t.kind == PNX_T_NAME && type_state) { // type NAME proc ... end opens nothing
            if (type_state == 1) {
                type_state = 2;
            } else {
                skip_end = skip_end || (t.length == 4 && __builtin_memcmp(text + t.start, "proc", 4) == 0);
                type_state = 0;
            }
        } else if (t.kind != PNX_T_RESERVED && type_state == 2) {
            type_state = 0;
        }
        if (t.kind != PNX_T_RESERVED || parens)
            continue;
        switch (t.word) {
        case PNX_KW_forward:
            decl = 1;
            continue;
        case PNX_KW_extern:
            skip_end = true;
            continue;
        case PNX_KW_type:
            type_state = 1;
            continue;
        case PNX_KW_def: case PNX_KW_test: case PNX_KW_record:
            named = depth == 0 || t.word == PNX_KW_record;
            await_do = t.word != PNX_KW_record;
            if (depth < MAX_OPEN)
                open[depth] = (typeof(open[0])){t.word, 0, 0};
            ++depth;
            break;
        case PNX_KW_do:
            if (await_do) { // the body of a def or test: its do opens nothing more
                await_do = false;
                continue;
            }
            [[fallthrough]];
        case PNX_KW_if: case PNX_KW_loop: case PNX_KW_match: case PNX_KW_otherwise: case PNX_KW_or_else:
        case PNX_KW_defer:
            if (depth < MAX_OPEN)
                open[depth] = (typeof(open[0])){t.word, 0, 0};
            ++depth;
            break;
        case PNX_KW_end:
            if (skip_end) {
                skip_end = false;
                break;
            }
            if (depth) {
                --depth;
                if (depth == 0)
                    closed = open[0].kind;
            }
            break;
        default:
            break;
        }
    }
    blocks_closed = closed == PNX_KW_NONE ? 0 : closed == PNX_KW_do ? 2 : 1;
    static const char *const kinds[PNX_KW_COUNT] = {
        [PNX_KW_def] = "def", [PNX_KW_test] = "test", [PNX_KW_record] = "record", [PNX_KW_do] = "do",
        [PNX_KW_if] = "if", [PNX_KW_loop] = "loop", [PNX_KW_match] = "match",
        [PNX_KW_otherwise] = "otherwise", [PNX_KW_or_else] = "or_else", [PNX_KW_defer] = "defer",
    };
    for (uint32_t k = 0; k < depth && k < MAX_OPEN; ++k) {
        const char *kind = kinds[open[k].kind];
        blocks_put(kind, __builtin_strlen(kind));
        if (open[k].length) {
            blocks_put(" ", 1);
            blocks_put((const char *)text + open[k].start, open[k].length);
        }
        blocks_put("\n", 1);
    }
    return (int32_t)depth;
}
WASM_EXPORT("pnx_wasm_blocks_text") const char *pnx_wasm_blocks_text(void) { return blocks_text; }
WASM_EXPORT("pnx_wasm_blocks_length") uint32_t pnx_wasm_blocks_length(void) { return blocks_length; }
WASM_EXPORT("pnx_wasm_blocks_closed") uint32_t pnx_wasm_blocks_closed(void) { return blocks_closed; }

static const uint32_t *packed(pinax_str name, const pinax_value *value) {
    static uint32_t out[9];
    static uint8_t  float_text[40];
    pinax_value     v = *value;
    if (v.type.len == 5 && __builtin_memcmp(v.type.ptr, "float", 5) == 0) // the bits of a double (D0112): its text in s
        v.s = (pinax_str){float_text, pnx_format_float(v.i, float_text)};
    const uint64_t i = (uint64_t)v.i;
    out[0] = v.kind;
    out[1] = (uint32_t)i;
    out[2] = (uint32_t)(i >> 32);
    out[3] = (uint32_t)(uintptr_t)name.ptr;
    out[4] = (uint32_t)name.len;
    out[5] = (uint32_t)(uintptr_t)v.type.ptr;
    out[6] = (uint32_t)v.type.len;
    out[7] = (uint32_t)(uintptr_t)v.s.ptr;
    out[8] = (uint32_t)v.s.len;
    return out;
}

WASM_EXPORT("pnx_wasm_close") void pnx_wasm_close(void) {
    if (state)
        pinax_close(state);
    state = NULL;
}
