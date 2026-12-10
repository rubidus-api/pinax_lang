// pinax_state.c - the part of the host interface the P0 interpreter implements (RFC-0010):
// a state inside the host's block, host words, loading and checking a bytecode container,
// finding and running words. The rest of pinax.h is declared but answers PINAX_ERR_STATE.

#include "pinax_internal.h"

#include <stdckdint.h>
#include <stddef.h>

static const uint8_t empty_bytes[1] = {0};

const pnx_opinfo pnx_ops_info[PNX_OP_COUNT] = {
#define PNX_INFO(name, number, a, b, c, shape, second, fails, roles) [PNX_##name] = {a, b, c, shape, second, fails, 1, roles},
    PNX_OPS(PNX_INFO)
#undef PNX_INFO
};
#define opinfo pnx_ops_info

static void mark_yields_all(pinax_state *st);
static void mark_yields_from(pinax_state *st, uint32_t base);

static const uint8_t width_bytes[PNX_W_COUNT] = {1, 2, 4, 8, 1, 2, 4};

// ---- small helpers -------------------------------------------------------------------

static bool text_equal(const char *a, const char *b) {
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool terminated(const char *text, size_t cap) {
    return __builtin_memchr(text, 0, cap) != NULL;
}

static bool copy_text(char *dst, size_t cap, const char *src) {
    size_t n = __builtin_strlen(src);
    if (n >= cap)
        return false;
    __builtin_memcpy(dst, src, n + 1);
    return true;
}

static pinax_err fail(pinax_state *st, pinax_err err, const char *text) {
    st->error_text = text;
    return err;
}

// A call that the callback running now may not make (spec 19, Callbacks; RFC-0058 G2). The state is the
// host's memory, written here through a const pointer only for the error text of the refusal.
pinax_err pnx_refused_in_callback(const pinax_state *state) {
    static const char *const text[] = {
        "", "not allowed inside a host procedure", "not allowed inside the barrier function",
        "not allowed inside the trace function", "not allowed inside the task fault function",
        "not allowed inside the diag function", "not allowed inside a handle type's close function",
        "not allowed inside the extern resolver",
    };
    pinax_state *st = (pinax_state *)state;
    return fail(st, PINAX_ERR_STATE, text[st->callback < sizeof text / sizeof text[0] ? st->callback : 0]);
}

// Bytes from the block, zeroed. NULL when the block is too small; st->needed then says how
// much would have been enough so far.
static void *take(pinax_state *st, size_t bytes, size_t align) {
    size_t at = (st->used + align - 1) & ~(align - 1);
    if (bytes > SIZE_MAX - at)
        return NULL;
    if (at + bytes > st->block_len) {
        st->needed = at + bytes;
        return NULL;
    }
    st->used = at + bytes;
    __builtin_memset(st->block + at, 0, bytes);
    return st->block + at;
}

void *pnx_take(pinax_state *st, size_t bytes, size_t align) {
    return take(st, bytes, align);
}

// Scratch taken since `mark` is given back. The one way back, as take() is the one way in:
// a record of what the block holds, if take() ever keeps one, is kept here too.
static void give_back(pinax_state *st, size_t mark) {
    st->used = mark;
}

// ---- the parts of the program ------------------------------------------------------------

static const size_t part_item[PNX_PARTS] = {
    sizeof(pnx_wordrec), sizeof(pnx_globalrec), sizeof(pnx_importrec), sizeof(int64_t), sizeof(pnx_sconst),
    sizeof(uint32_t),    1,                     sizeof(pnx_linerec),   sizeof(pnx_localrec), sizeof(pnx_sconst),
    sizeof(pnx_counts),  1,                     sizeof(pnx_host *),    sizeof(pnx_global)};

static void *part_get(const pinax_state *st, unsigned part) {
    switch (part) {
    case PNX_PART_WORDS: return (void *)(uintptr_t)st->words;
    case PNX_PART_GLOBALRECS: return (void *)(uintptr_t)st->globalrecs;
    case PNX_PART_IMPORTRECS: return (void *)(uintptr_t)st->importrecs;
    case PNX_PART_ICONST: return (void *)(uintptr_t)st->iconst;
    case PNX_PART_SCONST: return (void *)(uintptr_t)st->sconst;
    case PNX_PART_CODE: return (void *)(uintptr_t)st->code;
    case PNX_PART_STRBYTES: return (void *)(uintptr_t)st->segment[PNX_SEG_CONST];
    case PNX_PART_LINES: return (void *)(uintptr_t)st->lines;
    case PNX_PART_LOCALS: return (void *)(uintptr_t)st->localrecs;
    case PNX_PART_ERRS: return (void *)(uintptr_t)st->errs;
    case PNX_PART_WCOUNTS: return st->word_counts;
    case PNX_PART_PROVEN: return st->proven;
    case PNX_PART_IMPORTS: return (void *)(uintptr_t)st->imports;
    default: return st->globals;
    }
}

static void part_set(pinax_state *st, unsigned part, void *p) {
    switch (part) {
    case PNX_PART_WORDS: st->words = p; break;
    case PNX_PART_GLOBALRECS: st->globalrecs = p; break;
    case PNX_PART_IMPORTRECS: st->importrecs = p; break;
    case PNX_PART_ICONST: st->iconst = p; break;
    case PNX_PART_SCONST: st->sconst = p; break;
    case PNX_PART_CODE: st->code = p; break;
    case PNX_PART_STRBYTES: st->segment[PNX_SEG_CONST] = p; break;
    case PNX_PART_LINES: st->lines = p; break;
    case PNX_PART_LOCALS: st->localrecs = p; break;
    case PNX_PART_ERRS: st->errs = p; break;
    case PNX_PART_WCOUNTS: st->word_counts = p; break;
    case PNX_PART_PROVEN: st->proven = p; break;
    case PNX_PART_IMPORTS: st->imports = p; break;
    default: st->globals = p; break;
    }
}

// How many items a part holds: the count of the program it belongs to.
static uint32_t part_count(const pinax_state *st, unsigned part) {
    const pnx_head *h = st->head;
    if (!h)
        return 0;
    switch (part) {
    case PNX_PART_WORDS: case PNX_PART_WCOUNTS: return h->n_words;
    case PNX_PART_GLOBALRECS: case PNX_PART_GLOBALS: return h->n_globals;
    case PNX_PART_IMPORTRECS: case PNX_PART_IMPORTS: return h->n_imports;
    case PNX_PART_ICONST: return h->n_iconst;
    case PNX_PART_SCONST: return h->n_sconst;
    case PNX_PART_CODE: case PNX_PART_PROVEN: return h->n_code;
    case PNX_PART_STRBYTES: return h->n_strbytes;
    case PNX_PART_LINES: return h->n_lines;
    case PNX_PART_ERRS: return h->n_errs;
    default: return h->n_locals;
    }
}

// Room for `add` more items in a part: in place when the capacity allows, else a new segment of
// twice the size with the items so far copied in (the old one is dead room until the next
// compaction). The items past the count are zeroed either way.
static bool part_room(pinax_state *st, unsigned part, uint32_t add) {
    const uint32_t count = part_count(st, part);
    const size_t   item = part_item[part];
    uint8_t       *at = part_get(st, part);
    if ((uint64_t)count + add > st->part_cap[part]) {
        uint64_t cap = (uint64_t)st->part_cap[part] * 2;
        if (cap < (uint64_t)count + add)
            cap = (uint64_t)count + add;
        if (cap < 16)
            cap = 16;
        if (cap > UINT32_MAX || cap * item > SIZE_MAX / 2)
            return false;
        uint8_t *p = take(st, (size_t)cap * item, 16);
        if (!p)
            return false;
        if (count)
            __builtin_memcpy(p, at, (size_t)count * item);
        part_set(st, part, p);
        st->part_cap[part] = (uint32_t)cap;
        return true;
    }
    if (add)
        __builtin_memset(at + (size_t)count * item, 0, (size_t)add * item);
    return true;
}

pnx_program pnx_program_now(const pinax_state *st) {
    pnx_program p = {.head = st->head, .globals = st->globals, .seg_const = st->segment[PNX_SEG_CONST],
                     .seg_global = st->segment[PNX_SEG_GLOBAL], .symbols = st->symbols, .used = st->used,
                     .n_hosts = st->n_hosts};
    if (st->head)
        p.counts = *st->head;
    for (unsigned part = 0; part < PNX_PARTS; ++part) {
        p.parts[part] = part_get(st, part);
        p.caps[part] = st->part_cap[part];
    }
    return p;
}

void pnx_program_restore(pinax_state *st, const pnx_program *p) {
    st->calls.n = st->fail_n = 0; // places of code that goes away
    st->counts = p->counts;
    st->head = p->head ? &st->counts : NULL;
    for (unsigned part = 0; part < PNX_PARTS; ++part) {
        part_set(st, part, p->parts[part]);
        st->part_cap[part] = p->caps[part];
    }
    const bool traded = st->undo_pending;
    if (traded) { // a redefine traded a word's code in place: the record and the locals go back
        st->undo_pending = false;
        if (st->head && st->undo_old < st->head->n_words)
            ((pnx_wordrec *)(uintptr_t)st->words)[st->undo_old] = st->undo_word;
        for (uint32_t k = 0; st->head && k < st->head->n_locals; ++k) {
            pnx_localrec rec;
            uint8_t     *at = (uint8_t *)(uintptr_t)st->localrecs + (size_t)k * sizeof rec;
            __builtin_memcpy(&rec, at, sizeof rec);
            if (rec.word == st->undo_new) {
                rec.word = st->undo_old;
                __builtin_memcpy(at, &rec, sizeof rec);
            }
        }
    }
    st->segment[PNX_SEG_CONST] = p->seg_const;
    st->segment[PNX_SEG_GLOBAL] = p->seg_global;
    st->symbols = p->symbols;
    st->used = p->used;
    st->n_hosts = p->n_hosts;
    st->suspended = false;
    st->loading = false;
    if (traded && st->head) { // the marks were worked out over the traded code: again over the code put back
        const size_t needed = st->needed; // the pass's scratch is no size the host is told (as prove_word)
        mark_yields_all(st);
        st->needed = needed;
    }
}

// ---- signatures ------------------------------------------------------------------------

static bool is_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static bool token_is(const char *start, size_t len, const char *word) {
    return __builtin_strlen(word) == len && __builtin_memcmp(start, word, len) == 0;
}

// After a type's name, `:BASE`: an extern's distinct type laid out as its base (`label:str`, D0117). The base
// takes the place of the type for counting and layout; false when the colon has no name after it.
static bool sig_base(const char **p, const char **type, size_t *type_len) {
    if (**p != ':')
        return true;
    const char *b = ++*p;
    while (is_name_char(**p))
        ++*p;
    *type = b;
    *type_len = (size_t)(*p - b);
    return *type_len != 0;
}

bool pnx_signature_counts(const char *sig, pnx_counts *out) {
    pnx_counts n = {0};
    const char *p = sig;
    while (*p == ' ')
        ++p;
    if (*p++ != '(')
        return false;
    bool results = false;
    unsigned tokens = 0;        // names seen in the parameter being read
    unsigned most = 3;          // [name] [owned] type; [name] index T RECORD.FIELD is four (RFC-0065)
    const char *type = NULL;    // its last name is the type
    size_t type_len = 0;
    for (;;) {
        while (*p == ' ')
            ++p;
        const char *start = p;
        while (is_name_char(*p))
            ++p;
        if (most == 4 && *p == '.' && p > start && is_name_char(p[1])) // the key of an index: RECORD.FIELD
            for (++p; is_name_char(*p);)
                ++p;
        size_t len = (size_t)(p - start);
        bool is_gives = len && token_is(start, len, "gives");
        bool is_or = len && token_is(start, len, "or");
        if (len && !is_gives && !is_or) {
            if (tokens < 2 && token_is(start, len, "index"))
                most = 4;
            if (++tokens > most)
                return false;
            type = start;
            type_len = len;
            if (!sig_base(&p, &type, &type_len))
                return false;
            continue;
        }
        // a parameter ends here
        if (tokens) {
            // a float is the 64 bits of a double in an int slot (D0112)
            // cstr: a str handed to a C function as a NUL-terminated copy (extern only)
            uint8_t *slot = token_is(type, type_len, "str") || token_is(type, type_len, "cstr")
                                ? (results ? &n.str_results : &n.str_args)
                                                           : (results ? &n.int_results : &n.int_args);
            if (*slot == UINT8_MAX)
                return false;
            ++*slot;
            tokens = 0;
            most = 3;
        }
        if (is_gives) {
            if (results)
                return false;
            results = true;
        } else if (is_or) {
            while (*p == ' ')
                ++p;
            if (__builtin_strncmp(p, "fail", 4) != 0 || is_name_char(p[4]))
                return false;
            p += 4;
            while (*p == ' ')
                ++p;
            if (*p != ')')
                return false;
            n.fails = true;
        } else if (*p == ',') {
            ++p;
        } else if (*p != ')') {
            return false;
        }
        if (*p == ')') {
            ++p;
            break;
        }
    }
    while (*p == ' ')
        ++p;
    if (*p != 0 || n.str_args > PNX_MAX_STR_ARGS || n.str_results > PNX_MAX_STR_RESULTS)
        return false;
    *out = n;
    return true;
}

bool pnx_signature_widths(const char *sig, uint8_t args[PNX_MAX_WIDTHS], uint8_t results[PNX_MAX_WIDTHS]) {
    static const char *const names[] = {"u8", "u16", "u32", "u64", "i8", "i16", "i32"};
    __builtin_memset(args, 0, PNX_MAX_WIDTHS);
    __builtin_memset(results, 0, PNX_MAX_WIDTHS);
    const char *p = sig;
    while (*p == ' ')
        ++p;
    if (*p++ != '(')
        return false;
    bool     in_results = false;
    bool     coll = false; // the parameter is a collection: list u8
    unsigned tokens = 0, n_args = 0, n_results = 0;
    const char *type = NULL;
    size_t      type_len = 0;
    for (;;) {
        while (*p == ' ')
            ++p;
        const char *start = p;
        while (is_name_char(*p))
            ++p;
        if (coll && *p == '.' && p > start && is_name_char(p[1])) // the key of an index parameter: RECORD.FIELD
            for (++p; is_name_char(*p);)
                ++p;
        const size_t len = (size_t)(p - start);
        const bool is_gives = len && token_is(start, len, "gives"), is_or = len && token_is(start, len, "or");
        if (len && !is_gives && !is_or) {
            ++tokens;
            coll = coll || token_is(start, len, "list") || token_is(start, len, "array") || token_is(start, len, "queue") ||
                   token_is(start, len, "pool") || token_is(start, len, "index");
            type = start;
            type_len = len;
            if (!sig_base(&p, &type, &type_len))
                return false;
            continue;
        }
        if (tokens) { // a parameter ended: an integer one unless it is a str or a cstr
            if (!token_is(type, type_len, "str") && !token_is(type, type_len, "cstr")) {
                uint8_t width = 0;
                for (unsigned k = 0; k < 7; ++k) {
                    if (!coll && k != PNX_W_64 && token_is(type, type_len, names[k])) // of a collection the argument is its number
                        width = (uint8_t)(k + 1);
                }
                unsigned *n = in_results ? &n_results : &n_args;
                if (*n < PNX_MAX_WIDTHS)
                    (in_results ? results : args)[*n] = width;
                else if (width)
                    return false;
                ++*n;
            }
            tokens = 0;
            coll = false;
        }
        if (is_gives) {
            in_results = true;
        } else if (is_or) {
            break; // "or fail" ends it; pnx_signature_counts checked the rest
        } else if (*p == ',') {
            ++p;
        } else if (*p == ')') {
            break;
        } else {
            return false;
        }
    }
    return true;
}

// A word run by the host (RFC-0065): an input `index T RECORD.FIELD` is refused. The compiler checks at every call in
// the program that the index is over the table given for T; the host has no number of an index (pinax_global_find
// gives none), and a guessed one is not checked against the text of the signature. `index` is a word of the language,
// so as a whole word among the inputs it is the type of one.
static bool takes_index(const char *sig) {
    const char *p = sig;
    while (*p && *p != '(')
        ++p;
    while (*p) {
        while (*p && !is_name_char(*p))
            ++p;
        const char *start = p;
        while (is_name_char(*p))
            ++p;
        const size_t len = (size_t)(p - start);
        if (!len || token_is(start, len, "gives") || token_is(start, len, "or"))
            return false;
        if (token_is(start, len, "index"))
            return true;
    }
    return false;
}

// The widths of a host word's narrow results, kept with it (RFC-0025).
static bool host_widths(pnx_host *h) {
    uint8_t args[PNX_MAX_WIDTHS], results[PNX_MAX_WIDTHS];
    if (!pnx_signature_widths(h->signature, args, results))
        return false;
    for (unsigned k = PNX_HOST_WIDTHS; k < PNX_MAX_WIDTHS; ++k) {
        if (results[k])
            return false;
    }
    __builtin_memcpy(h->res_width, results, PNX_HOST_WIDTHS);
    return true;
}

// ---- opening ---------------------------------------------------------------------------

// The configuration may be the shorter one of a host built before hash_key, or before host_slots, was added.
static bool config_known(const pinax_config *config) {
    return config && (config->struct_size == sizeof *config || config->struct_size == PINAX_CONFIG_SIZE_NO_HOST_SLOTS ||
                      config->struct_size == PINAX_CONFIG_SIZE_NO_KEY);
}

pinax_err pinax_open(pinax_mem block, const pinax_config *config, pinax_state **out) {
    if (!out)
        return PINAX_ERR_ARGUMENT;
    *out = NULL;
    if (!block.ptr || !config_known(config) || config->reserved_0 != 0)
        return PINAX_ERR_ARGUMENT;
    uint32_t host_slots = PNX_DEFAULT_HOSTS;
    if (config->struct_size == sizeof *config) {
        if (config->reserved_1 != 0 || config->host_slots > 65535)
            return PINAX_ERR_ARGUMENT;
        if (config->host_slots)
            host_slots = config->host_slots;
    }
    uint8_t *base = block.ptr;
    size_t skip = (size_t)(-(uintptr_t)base & 15u);
    if (block.len < skip + sizeof(pinax_state))
        return PINAX_ERR_NO_ROOM;
    pinax_state *st = (pinax_state *)(void *)(base + skip);
    __builtin_memset(st, 0, sizeof *st);
    st->block = base + skip;
    st->block_len = block.len - skip;
    st->used = sizeof *st;
    st->int_slots = config->int_slots ? config->int_slots : 4096;
    st->str_slots = config->str_slots ? config->str_slots : 1024;
    st->region_len = config->region_bytes ? config->region_bytes : 65536;
    st->depth_max = st->int_slots / 4 < 64 ? 64 : st->int_slots / 4;
    st->budget = config->budget;
    st->diag = config->diag;
    st->diag_user = config->diag_user;
    // no key given: a fixed one, so that an index behaves the same from run to run
    static const uint8_t fixed_key[16] = {'p', 'i', 'n', 'a', 'x', ' ', 'i', 'n', 'd', 'e', 'x', ' ', 'k', 'e', 'y', '0'};
    bool given = false;
    for (unsigned k = 0; config->struct_size >= PINAX_CONFIG_SIZE_NO_HOST_SLOTS && k < 16; ++k)
        given = given || config->hash_key[k] != 0;
    __builtin_memcpy(st->hash_key, given ? config->hash_key : fixed_key, 16);
    st->error_text = "";

    st->host_slots = host_slots;
    st->hosts = take(st, sizeof(pnx_host) * host_slots, 16);
    st->ibank = st->hosts ? take(st, sizeof(int64_t) * st->int_slots, 16) : NULL;
    st->sbank = st->ibank ? take(st, sizeof(pnx_scell) * st->str_slots, 16) : NULL;
    st->ctrl = st->sbank ? take(st, sizeof(pnx_frame) * st->depth_max, 16) : NULL;
    st->region = st->ctrl ? take(st, st->region_len, 16) : NULL;
    st->handle_slots = config->handle_slots ? config->handle_slots : 64;
    st->handles = st->region ? take(st, sizeof(pnx_handle_slot) * st->handle_slots, 16) : NULL;
    if (!st->handles)
        return PINAX_ERR_NO_ROOM;
    for (uint32_t k = 0; k < st->handle_slots; ++k) // every slot is free: slot k links to k + 1
        st->handles[k].next_free = k + 1 < st->handle_slots ? k + 2 : 0;
    st->handle_free = 1;
    for (unsigned k = 0; k < PNX_SEG_COUNT; ++k)
        st->segment[k] = empty_bytes;
    st->segment[PNX_SEG_REGION] = st->region;
    st->segment[PNX_SEG_STATIC] = (const uint8_t *)pnx_static_text;
    *out = st;
    return PINAX_OK;
}

// Gives a slot back and, when asked, tells the host through the type's close function.
static void handle_drop(pinax_state *st, uint32_t slot, bool call_close) {
    pnx_handle_slot *h = &st->handles[slot];
    const pnx_handle_type *type = &st->handle_types[h->type - 1];
    void *object = h->object;
    ++h->generation; // even: free
    h->object = NULL;
    h->type = 0;
    h->next_free = st->handle_free;
    st->handle_free = slot + 1;
    --st->handles_open;
    if (call_close && type->close)
        PNX_CALL_OUT(st, PNX_CB_CLOSE, type->close(object, type->user));
}

// Closes every handle that is still open, or only those opened by run `run` (0: all).
static void handles_close(pinax_state *st, uint32_t run) {
    for (uint32_t k = 0; k < st->handle_slots; ++k) {
        if (st->handles[k].type && (run == 0 || st->handles[k].run == run))
            handle_drop(st, k, true);
    }
}

void pinax_close(pinax_state *state) {
    if (!PNX_CB_ALLOWS_OR_NULL(state, 0)) {
        (void)pnx_refused_in_callback(state);
        return;
    }
    if (state)
        handles_close(state, 0);
}

size_t pinax_needed(const pinax_state *state) {
    if (!PNX_CB_ALLOWS_OR_NULL(state, PNX_CB_READERS)) {
        (void)pnx_refused_in_callback(state);
        return 0;
    }
    return state ? state->needed : 0;
}

uint32_t pinax_version(void) {
    return PINAX_VERSION_NUMBER(PINAX_VERSION_MAJOR, PINAX_VERSION_MINOR, PINAX_VERSION_PATCH);
}

uint32_t pinax_abi(void) {
    return PINAX_ABI;
}

uint32_t pinax_features(void) {
    uint32_t f = 0;
#if !defined(PINAX_NO_REX)
    f |= PINAX_FEATURE_REX;
#endif
#if !defined(PINAX_NO_JSON)
    f |= PINAX_FEATURE_JSON;
#endif
#if !defined(PINAX_NO_CSV)
    f |= PINAX_FEATURE_CSV;
#endif
#if !defined(PINAX_NO_SHEET)
    f |= PINAX_FEATURE_SHEET;
#endif
#if !defined(PINAX_NO_TOML)
    f |= PINAX_FEATURE_TOML;
#endif
#if !defined(PINAX_NO_MD)
    f |= PINAX_FEATURE_MD;
#endif
#if !defined(PINAX_NO_COMPILER)
    f |= PINAX_FEATURE_COMPILER;
#endif
#if !defined(PINAX_NO_NATIVE)
    f |= PINAX_FEATURE_NATIVE;
#endif
#if !defined(PINAX_SMALL_FLOAT)
    f |= PINAX_FEATURE_FAST_FLOAT;
#endif
#if !defined(PINAX_SMALL_CRC)
    f |= PINAX_FEATURE_FAST_CRC;
#endif
#if !defined(PINAX_NO_FAILURE_TRACE)
    f |= PINAX_FEATURE_FAILURE_TRACE;
#endif
    return f;
}

pinax_str pinax_error_text(const pinax_state *state) {
    if (!PNX_CB_ALLOWS_OR_NULL(state, PNX_CB_READERS)) {
        (void)pnx_refused_in_callback(state);
        return (pinax_str){NULL, 0};
    }
    pinax_str text = {(const unsigned char *)state->error_text, __builtin_strlen(state->error_text)};
    return text;
}

// ---- host words --------------------------------------------------------------------------

pinax_err pinax_register(pinax_state *st, const char *module, const pinax_word_def *defs, size_t count) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !module || (!defs && count))
        return PINAX_ERR_ARGUMENT;
    for (size_t k = 0; k < count; ++k) // a flag this library does not know (RFC-0058 B4): nothing is registered
        if (defs[k].flags & ~(uint32_t)(PINAX_WORD_PURE | PINAX_WORD_AWAITABLE | PINAX_WORD_KEEP_STR | PINAX_WORD_READS |
                                        PINAX_WORD_WRITES))
            return fail(st, PINAX_ERR_ARGUMENT, "host word: a flag this library does not know");
    if (st->from_image) { // the host words of the image, given again: same name, signature and flags
        for (size_t k = 0; k < count; ++k) {
            pnx_host *h = NULL;
            for (uint32_t j = 0; !h && j < st->n_hosts; ++j) {
                if (st->hosts[j].module[0] != '@' && text_equal(st->hosts[j].module, module) && defs[k].name &&
                    text_equal(st->hosts[j].name, defs[k].name))
                    h = &st->hosts[j];
            }
            if (!h)
                return fail(st, PINAX_ERR_NOT_FOUND, "not a host word of the image");
            if (!defs[k].fn || !defs[k].signature || !text_equal(h->signature, defs[k].signature) ||
                h->flags != defs[k].flags)
                return fail(st, PINAX_ERR_SIGNATURE, "the host word of the image has another signature or flags");
            h->fn = defs[k].fn;
            h->user = defs[k].user;
        }
        return PINAX_OK;
    }
    if (st->head)
        return fail(st, PINAX_ERR_STATE, "host words must be registered before code is loaded");
    // a standard module is part of the language: `use str .` never finds a host word of it (RFC-0060 5.3)
    static const char *const standard[] = {"str", "fmt", "hash", "encode", "bytes", "ptn", "rex", "json",
                                           "csv", "sheet", "toml", "md", "args", "f", "arr"};
    for (size_t k = 0; k < sizeof standard / sizeof standard[0]; ++k)
        if (text_equal(module, standard[k]))
            return fail(st, PINAX_ERR_ARGUMENT, "host word: the module has the name of a standard module");
    if (count > st->host_slots - st->n_hosts)
        return fail(st, PINAX_ERR_NO_ROOM, "too many host words: give the state more host_slots");
    for (size_t k = 0; k < count; ++k) {
        pnx_host *h = &st->hosts[st->n_hosts];
        if (!defs[k].name || !defs[k].signature || !defs[k].fn || !copy_text(h->module, sizeof h->module, module) ||
            !copy_text(h->name, sizeof h->name, defs[k].name) ||
            !copy_text(h->signature, sizeof h->signature, defs[k].signature) ||
            !pnx_signature_counts(h->signature, &h->counts) || !host_widths(h))
            return fail(st, PINAX_ERR_ARGUMENT, "host word: bad name or signature");
        h->fn = defs[k].fn;
        h->user = defs[k].user;
        h->flags = defs[k].flags;
        ++st->n_hosts;
    }
    return PINAX_OK;
}

pinax_err pinax_store(pinax_state *st, const char *name, size_t bytes, void **out) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_BIT(PNX_CB_HOST)))
        return pnx_refused_in_callback(st);
    if (!st || !name || !bytes || !out)
        return PINAX_ERR_ARGUMENT;
    *out = NULL;
    for (uint32_t k = 0; k < st->n_stores; ++k) {
        if (text_equal(st->stores[k].name, name)) {
            if (st->stores[k].bytes != bytes)
                return fail(st, PINAX_ERR_ARGUMENT, "store: this name was taken with another size");
            *out = st->stores[k].ptr;
            return PINAX_OK;
        }
    }
    if (st->head || st->from_image)
        return fail(st, PINAX_ERR_STATE, "store: memory of the state is taken before code is loaded");
    if (st->n_stores == PNX_MAX_STORES)
        return fail(st, PINAX_ERR_NO_ROOM, "store: no name is left");
    if (!name[0] || !copy_text(st->stores[st->n_stores].name, sizeof st->stores[0].name, name))
        return fail(st, PINAX_ERR_ARGUMENT, "store: a name has 1 to 15 characters");
    uint8_t *ptr = take(st, bytes, 16);
    if (!ptr)
        return fail(st, PINAX_ERR_NO_ROOM, "store: the block has no room");
    st->stores[st->n_stores].ptr = ptr;
    st->stores[st->n_stores++].bytes = bytes;
    *out = ptr;
    return PINAX_OK;
}

pinax_state *pinax_call_state(pinax_call *call) {
    return call->state;
}

pinax_mem pinax_call_alloc(pinax_call *call, size_t bytes) {
    pinax_mem mem = {pnx_region_alloc(call->state, bytes), bytes};
    if (!mem.ptr)
        mem.len = 0;
    return mem;
}

pinax_mem pinax_call_buffer(pinax_call *call, int64_t buffer, size_t written) {
    const pinax_state *st = call->state;
    const pinax_mem none = {NULL, 0};
    if (!st->head || buffer < 0 || buffer >= (int64_t)st->head->n_globals)
        return none;
    const pnx_global *g = &st->globals[buffer];
    if (g->kind != PNX_G_BUFFER || g->shared)
        return none;
    uint64_t used;
    __builtin_memcpy(&used, g->ptr, 8);
    if (written > g->capacity - used)
        return none;
    used += written;
    __builtin_memcpy(g->ptr, &used, 8);
    const pinax_mem room = {g->ptr + 8 + used, (size_t)(g->capacity - used)};
    return room;
}

// ---- loading -----------------------------------------------------------------------------

static bool is_failure_word(uint32_t op) {
    return op == PNX_JMP || op == PNX_RETF || op == PNX_FAIL || op == PNX_FAILR;
}

static bool reg_ok(uint32_t kind, uint32_t value, const pnx_wordrec *word, uint32_t n_globals) {
    switch (kind) {
    case PNX_K_I: return value < word->int_cells;
    case PNX_K_S: return value < word->str_cells;
    case PNX_K_G: return value < n_globals;
    default: return true;
    }
}

// The compare of a far compare and branch (PNX_X_JUMP) is the near one's; for any other instruction, itself.
static uint32_t far_base(uint32_t op) {
    switch (op) {
    case PNX_JEQF: return PNX_JEQ;
    case PNX_JNEF: return PNX_JNE;
    case PNX_JLTF: return PNX_JLT;
    case PNX_JLEF: return PNX_JLE;
    case PNX_JEQIF: return PNX_JEQI;
    case PNX_JNEIF: return PNX_JNEI;
    case PNX_JLTIF: return PNX_JLTI;
    case PNX_JGEIF: return PNX_JGEI;
    default: return op;
    }
}

// Where a jump goes, or -1 for an instruction that does not jump.
static int64_t jump_of(const uint32_t *code, uint32_t i) {
    const uint32_t w = code[i];
    const pnx_opinfo info = opinfo[w & 0xffu];
    if (info.shape == PNX_F_AX)
        return (int64_t)i + 1 + ((int32_t)w >> 8);
    if (info.shape == PNX_F_ABC && info.c == PNX_K_J)
        return (int64_t)i + 1 + (int8_t)(w >> 24);
    if (info.shape == PNX_F_ABC && info.second == PNX_X_JUMP) // far: the offset is the next word, counted from the one after it
        return (int64_t)i + 2 + (int32_t)code[i + 1];
    return -1;
}

// An instruction that can make code run again: a jump back, a call (the callee may call again),
// a tail call. The budget is charged by a CHECK right before each, so that no run goes on for
// ever: a hand-made container without them would never be suspended.
static bool repeats(const uint32_t *code, uint32_t i) {
    const uint32_t op = code[i] & 0xffu;
    if (op == PNX_CALL || op == PNX_CALLR || op == PNX_TCALL)
        return true;
    const int64_t target = jump_of(code, i);
    return target >= 0 && target <= (int64_t)i;
}

// SORT and SORTBY at code[i]: flags it knows; for SORT an array or list of integers, or with
// PNX_SORT_STR of str(N) cells (rows of at most 256 bytes); for SORTBY an array or list of 8-byte
// cells and a field inside the records of a table. At most one of the two globals is chosen by a
// GSEL. A sort of a global named here needs a work area of a cell for each of its cells.
static const char *sort_check(const pinax_state *st, const uint32_t *code, uint32_t i, const uint8_t *heads) {
    const uint32_t w = code[i], op = w & 0xffu, flags = (w >> 8) & 0xffu, bx = w >> 16;
    const uint32_t x = op == PNX_SORTBY ? code[i + 1] : 0, n_globals = st->head->n_globals;
    if ((flags & ~(uint32_t)PNX_SORT_FLAGS) || (op == PNX_SORT && (flags & PNX_SORT_ROWS)) ||
        ((flags & PNX_SORT_FLOAT) && (flags & (PNX_SORT_STR | PNX_SORT_U64))))
        return "code: unknown flags of a sort";
    const bool sbx = bx == PNX_GSELECTED, sx = op == PNX_SORTBY && (x & 0xfffu) == PNX_FSELECTED;
    if (sbx && sx)
        return "code: a sort by a field with both globals chosen";
    if ((sbx || sx) && heads[i] != 2)
        return "code: a selected global without its GSEL";
    const uint32_t gsel_kind = sbx || sx ? (code[i - 2] >> 16) & 0xffu : 0, gsel_elem = sbx || sx ? code[i - 1] : 0;
    if ((!sbx && bx >= n_globals) || (op == PNX_SORTBY && !sx && (x & 0xfffu) >= n_globals))
        return "code: global outside its table";
    const uint32_t kind = sbx ? gsel_kind : st->globals[bx].kind, elem = sbx ? gsel_elem & 0xffffu : st->globals[bx].elem_bytes;
    const bool str_cells = op == PNX_SORT && (flags & PNX_SORT_STR);
    if (str_cells ? (kind != PNX_G_ROWS && kind != PNX_G_TABLE) || elem == 0 || elem > 256
                  : (kind != PNX_G_ARRAY && kind != PNX_G_LIST) || (op == PNX_SORTBY && elem != 8))
        return "code: a sort of a global of the wrong kind";
    if (!sbx && st->globals[bx].shared)
        return "code: a shared global is written";
    if (op == PNX_SORTBY) {
        const uint32_t table = x & 0xfffu, offset = (x >> 12) & 0xfffu, extra = x >> 24;
        const uint32_t tkind = sx ? gsel_kind : st->globals[table].kind, telem = sx ? gsel_elem : st->globals[table].elem_bytes;
        const bool is_text = (flags & PNX_SORT_STR) != 0;
        if (tkind != PNX_G_TABLE && tkind != PNX_G_ROWS && !(tkind == PNX_G_POOL && (flags & PNX_SORT_ROWS)))
            return "code: a sort by a field of a global that holds no rows";
        if (!is_text && extra >= PNX_W_COUNT)
            return "code: unknown field width";
        if (offset + (is_text ? 1u + extra : width_bytes[extra]) > telem)
            return "code: field outside its record";
    }
    if (!sbx) { // so that the sort cannot fail
        uint32_t most = 0;
        for (uint32_t k = 0; k < n_globals; ++k) {
            if (st->globals[k].work && st->globals[k].capacity > most)
                most = st->globals[k].capacity;
        }
        if (most < st->globals[bx].capacity)
            return "code: a sort without a work area of a cell for each cell it sorts";
    }
    return NULL;
}

// Checks the shape of one word's code: every register inside the window, every index inside
// its table, every jump onto an instruction of the same word, a failure word after every
// operation that can fail. Types are not checked here (P1).
static const char *check_word(const pinax_state *st, uint32_t index, span range, uint8_t *heads) {
    const pnx_head *head = st->head;
    const pnx_wordrec *word = &st->words[index];
    const pnx_counts counts = st->word_counts[index];
    const uint32_t *code = st->code;
    if (counts.int_args > word->int_cells || counts.int_results > word->int_cells ||
        counts.str_args > word->str_cells || counts.str_results > word->str_cells)
        return "word: window smaller than its arguments or results";
    if (range.begin >= range.end)
        return "word: no code";

    uint32_t last = range.begin;
    for (uint32_t i = range.begin; i < range.end;) {
        const uint32_t op = code[i] & 0xffu;
        if (!opinfo[op].known)
            return "code: unknown instruction";
        if (!heads[i])
            heads[i] = 1;
        last = i;
        i += opinfo[op].second ? 2 : 1;
        if (i > range.end)
            return "code: instruction cut off";
        if (op == PNX_GSEL) { // the next instruction uses the global it chose: not a jump target
            if (i == range.end)
                return "code: GSEL at the end of a word";
            heads[i] = 2;
        }
    }
    const uint32_t last_op = code[last] & 0xffu;
    if (last_op != PNX_JMP && last_op != PNX_RET && last_op != PNX_RETOK && last_op != PNX_RETF &&
        last_op != PNX_FAIL && last_op != PNX_FAILR && last_op != PNX_TCALL && last_op != PNX_FAULT)
        return "word: code runs off the end";

    for (uint32_t i = range.begin; i < range.end;) {
        const uint32_t w = code[i], op = w & 0xffu;
        const pnx_opinfo info = opinfo[op];
        const uint32_t a = (w >> 8) & 0xffu, b = (w >> 16) & 0xffu, c = w >> 24, bx = w >> 16;
        const uint32_t next = i + (info.second ? 2u : 1u);
        const uint32_t x = info.second ? code[i + 1] : 0;
        bool fails = info.fails;
        int64_t target = -1;

        switch (info.shape) {
        case PNX_F_ABC:
            if (!reg_ok(info.a, a, word, head->n_globals) || !reg_ok(info.b, b, word, head->n_globals) ||
                !reg_ok(info.c, c, word, head->n_globals))
                return "code: register or global outside its table";
            if (info.c == PNX_K_J)
                target = (int64_t)i + 1 + (int8_t)c;
            else if (info.second == PNX_X_JUMP)
                target = (int64_t)i + 2 + (int32_t)x;
            break;
        case PNX_F_IMM:
            if (!reg_ok(info.a, a, word, head->n_globals))
                return "code: register outside the window";
            break;
        case PNX_F_ICONST:
            if (!reg_ok(info.a, a, word, head->n_globals) || bx >= head->n_iconst)
                return "code: integer constant outside its table";
            break;
        case PNX_F_SCONST:
            if (!reg_ok(info.a, a, word, head->n_globals) || bx >= head->n_sconst)
                return "code: string constant outside its table";
            break;
        case PNX_F_GLOBAL:
            if (!reg_ok(info.a, a, word, head->n_globals) || (bx >= head->n_globals && bx != PNX_GSELECTED))
                return "code: global outside its table";
            break;
        default: // PNX_F_AX
            target = (int64_t)i + 1 + ((int32_t)w >> 8);
            break;
        }
        if (op == PNX_SHEET || op == PNX_SHEETF || op == PNX_SHEETR || op == PNX_SHEETRF) { // RFC-0042
            uint32_t ni, ri;
            bool     si, sr;
            if (c >= PNX_SHW_COUNT)
                return "code: unknown word of sheet";
            const pnx_shword *sw = &pnx_shwords[c];
            pnx_sheet_regs(sw, &ni, &ri, &si, &sr);
            if (a + (ni > ri ? ni : ri) > word->int_cells || ((si || sr) && b >= word->str_cells) ||
                ((pnx_shhas(sw->flags, 'F')) != (op == PNX_SHEETF || op == PNX_SHEETRF)) ||
                ((pnx_shhas(sw->flags, 'R')) != (op == PNX_SHEETR || op == PNX_SHEETRF)))
                return "code: sheet instruction outside the window or of the wrong kind";
            if (pnx_shhas(sw->flags, 'O') && (heads[i] != 2 || (code[i - 2] & 0xffu) != PNX_GSEL ||
                                              ((code[i - 2] >> 16) & 0xffu) != PNX_G_BUFFER || x == PNX_GSELECTED))
                return "code: a sheet word of a file without the GSEL of its buffer";
        }
        if (op == PNX_LMOD) { // RFC-0060: the registers, the collection, what its cells are
            const uint32_t sub = c & PNX_LM_OP, gi = x & 0xffffu, from = x >> 16;
            const bool     sel = gi == PNX_GSELECTED, text = (c & PNX_LM_TEXT) != 0;
            if (sub >= PNX_LM_COUNT || (c & ~(uint32_t)(PNX_LM_OP | PNX_LM_TEXT | PNX_LM_U64 | PNX_LM_FLOAT)) ||
                ((c & (PNX_LM_U64 | PNX_LM_FLOAT)) && (sub != PNX_LM_FIND || text || (c & PNX_LM_U64 && c & PNX_LM_FLOAT))) ||
                (from && sub != PNX_LM_COPY))
                return "code: unknown operation of a list";
            if (sel ? heads[i] != 2 : gi >= head->n_globals)
                return sel ? "code: a selected global without its GSEL" : "code: global outside its table";
            const uint32_t kind = sel ? (code[i - 2] >> 16) & 0xffu : st->globals[gi].kind;
            const uint32_t elem = sel ? code[i - 1] & 0xffffu : st->globals[gi].elem_bytes;
            const bool     rows = kind == PNX_G_ROWS || kind == PNX_G_TABLE, lists = kind == PNX_G_LIST || kind == PNX_G_ROWS;
            if ((!rows && kind != PNX_G_ARRAY && kind != PNX_G_LIST) || (text && (!rows || elem == 0 || elem > 256)) ||
                ((sub == PNX_LM_INS || sub == PNX_LM_DEL) && !lists) || (sub == PNX_LM_FIND && rows && !text))
                return "code: global of the wrong kind";
            if (sel && rows && !elem)
                return "code: a selected global of no size";
            if (sub != PNX_LM_FIND && !sel && st->globals[gi].shared)
                return "code: a shared global is written";
            if (from > head->n_globals)
                return "code: global outside its table";
            uint32_t ni, ri;
            bool     si, so;
            pnx_lmod_regs(c, rows && !text, !from, &ni, &ri, &si, &so);
            if (a + (ni > ri ? ni : ri) > word->int_cells || ((si || so) && b >= word->str_cells))
                return "code: list instruction outside the window";
        }
        if (op == PNX_TXT || op == PNX_TXTF || op == PNX_TXTW || op == PNX_TXTWF) { // RFC-0046
            uint32_t ni, ri, si, so;
            if (c >= PNX_TXW_COUNT)
                return "code: unknown text word";
            const pnx_txword *tw = &pnx_txwords[c];
            pnx_text_regs(tw, &ni, &ri, &si, &so);
            if (a + (ni > ri ? ni : ri) > word->int_cells || b + (si > so ? si : so) > word->str_cells ||
                pnx_txhas(tw->flags, 'F') != (op == PNX_TXTF || op == PNX_TXTWF) ||
                pnx_txhas(tw->flags, 'W') != (op == PNX_TXTW || op == PNX_TXTWF))
                return "code: text instruction outside the window or of the wrong kind";
        }
        // every jump, the far ones too: a target below 0 is checked like any other
        if (target >= 0 || info.c == PNX_K_J || info.shape == PNX_F_AX || info.second == PNX_X_JUMP) {
            if (target < range.begin || target >= range.end || heads[target] != 1)
                return "code: jump outside the word or into an instruction";
        }
        if (repeats(code, i) && (i == range.begin || heads[i - 1] != 1 || (code[i - 1] & 0xffu) != PNX_CHECK ||
                                 code[i - 1] >> 16 == 0))
            return "code: a jump back or a call without a CHECK that charges the budget right before it";
        if (target >= 0 && repeats(code, (uint32_t)target))
            return "code: a jump onto a jump back or a call, past its CHECK";

        // what each instruction needs of the global it names
        uint32_t want = PNX_G_COUNT, global = 0;
        switch (op) {
        case PNX_GETG: case PNX_SETG: want = PNX_G_INT; global = bx; break;
        case PNX_AGET: case PNX_ASET: want = PNX_G_ARRAY; global = c; break; // or a list, below
        case PNX_GLEN: case PNX_GCLEAR: want = PNX_G_COUNT + 1; global = bx; break; // any collection
        case PNX_GCAP: want = PNX_G_COUNT + 2; global = bx; break; // any collection, a buffer, a pool or an index
        case PNX_ADDROW: want = PNX_G_ROWS; global = bx; break;
        case PNX_BCAT: case PNX_BCATI: case PNX_BTRUNC: want = PNX_G_BUFFER; global = bx; break;
        case PNX_QPUT: case PNX_QTAKE: case PNX_QPEEK: case PNX_QWTAKE: case PNX_QWPUT: want = PNX_G_QUEUE; global = bx; break;
        case PNX_PALLOC: case PNX_PFREE: want = PNX_G_POOL; global = bx; break;
        case PNX_PALIVE: want = PNX_G_POOL; global = c; break;
        case PNX_IXPUT: case PNX_IXDEL: want = PNX_G_INDEX; global = bx; break;
        case PNX_IXPUTO: want = PNX_G_INDEX; global = bx; break; // an index over a pool, below
        case PNX_IXGET: case PNX_IXGETS: case PNX_IXHAS: case PNX_IXHASS: want = PNX_G_INDEX; global = c; break;
        case PNX_LPUSH: case PNX_LPOP: want = PNX_G_LIST; global = bx; break;
        case PNX_LPUSHS: case PNX_LPOPS: want = PNX_G_ROWS; global = bx; break;
        case PNX_TSPAWN: case PNX_TRESUME: case PNX_TDONE: want = PNX_G_TASKS; global = c; break;
        case PNX_TCANCEL: case PNX_TRUNALL: want = PNX_G_TASKS; global = bx; break;
        case PNX_ROW: want = PNX_G_TABLE; global = c; break;
        case PNX_BCLEAR: case PNX_BVIEW: want = PNX_G_BUFFER; global = bx; break;
        case PNX_BPUT: case PNX_BPUTS: case PNX_BENC: case PNX_JPUTI: case PNX_JPUTS: case PNX_CPUTS: case PNX_CPUTI:
            want = PNX_G_BUFFER; global = c; break;
        case PNX_FGET: case PNX_FSET: case PNX_FGETS: case PNX_FSETS: want = PNX_G_TABLE; global = x & 0xfffu; break;
        default: break;
        }
        if (op == PNX_LCOPYR) { // a row of table x copied into list BX: rows of one size
            // one of the two may be the table a GSEL right before chose (RFC-0018)
            const bool sx = x == PNX_GSELECTED, sbx = bx == PNX_GSELECTED;
            if (sx && sbx)
                return "code: rows copied between two chosen tables";
            if ((sx || sbx) && heads[i] != 2)
                return "code: a selected global without its GSEL";
            const uint32_t gsel_kind = sx || sbx ? (code[i - 2] >> 16) & 0xffu : 0, gsel_elem = sx || sbx ? code[i - 1] : 0;
            if ((!sx && x >= head->n_globals) || (!sbx && bx >= head->n_globals))
                return "code: global outside its table";
            const uint32_t to_kind = sbx ? gsel_kind : st->globals[bx].kind, from_kind = sx ? gsel_kind : st->globals[x].kind;
            const uint32_t to_elem = sbx ? gsel_elem : st->globals[bx].elem_bytes, from_elem = sx ? gsel_elem : st->globals[x].elem_bytes;
            if (to_kind != PNX_G_ROWS || (from_kind != PNX_G_ROWS && from_kind != PNX_G_TABLE) || to_elem != from_elem)
                return "code: rows copied between tables of another kind or size";
            if (!sbx && st->globals[bx].shared)
                return "code: a shared global is written";
        } else if (op == PNX_LMOD) { // looked at above
        } else if (info.second == PNX_X_GLOBAL) { // a wide form: what its narrow form needs, of the global in x
            switch (op) {
            case PNX_AGETW: case PNX_ASETW: want = PNX_G_ARRAY; break;
            case PNX_ROWW: want = PNX_G_TABLE; break;
            case PNX_PALIVEW: want = PNX_G_POOL; break;
            case PNX_IXGETW: case PNX_IXGETSW: case PNX_IXHASW: case PNX_IXHASSW: want = PNX_G_INDEX; break;
            case PNX_POOLNX: want = PNX_G_POOL; break;
            case PNX_SHEET: case PNX_SHEETF: case PNX_SHEETR: case PNX_SHEETRF: case PNX_TXTW: case PNX_TXTWF: want = PNX_G_BUFFER; break;
            case PNX_BPUTW: case PNX_BPUTSW: case PNX_BENCW: case PNX_JPUTIW: case PNX_JPUTSW: case PNX_CPUTSW:
            case PNX_CPUTIW: want = PNX_G_BUFFER; break;
            default: want = PNX_G_TASKS; break; // TSPAWNW TRESUMEW TDONEW
            }
            global = x;
        }
        const bool sorts = op == PNX_SORT || op == PNX_SORTBY; // checked on their own, below
        // a global a reference chose: the GSEL right before says its kind and element size
        const bool selected = !sorts && (global == PNX_GSELECTED ||
                                         (info.second == PNX_X_FIELD && (x & 0xfffu) == PNX_FSELECTED));
        uint32_t sel_kind = PNX_G_COUNT, sel_elem = 0;
        if (selected) {
            if (heads[i] != 2 || want == PNX_G_COUNT)
                return "code: a selected global without its GSEL";
            sel_kind = (code[i - 2] >> 16) & 0xffu;
            sel_elem = code[i - 1];
        }
        if (want != PNX_G_COUNT) {
            if (!selected && global >= head->n_globals)
                return "code: global outside its table";
            const uint32_t kind = selected ? sel_kind : st->globals[global].kind;
            const bool ok = kind == want || (want == PNX_G_ARRAY && kind == PNX_G_LIST) ||
                            (op == PNX_BTRUNC && (kind == PNX_G_LIST || kind == PNX_G_ROWS)) ||
                            (want == PNX_G_TABLE && (kind == PNX_G_ROWS || (kind == PNX_G_POOL && op != PNX_ROW && op != PNX_ROWW))) ||
                            (want == PNX_G_COUNT + 1 && kind != PNX_G_INT && kind != PNX_G_BUFFER &&
                             kind != PNX_G_INDEX && kind != PNX_G_TASKS) ||
                            (want == PNX_G_COUNT + 2 && kind != PNX_G_INT && kind != PNX_G_TASKS); // GCAP: a pool or index
                                                                     // parameter's capacity too (RFC-0065)
            if (!ok)
                return "code: global of the wrong kind";
            if (!selected && pnx_writes_global(op) && st->globals[global].shared)
                return "code: a shared global is written";
            if (selected && want == PNX_G_TASKS)
                return "code: this global cannot be chosen by a reference";
            // a chosen pool or index (RFC-0065): what its table and key are is checked when it runs
            if (!selected && op == PNX_IXPUTO && st->globals[st->globals[global].key & 0xfffu].kind != PNX_G_POOL)
                return "code: a row given back to a pool the index is not over";
            if (!selected && (((op == PNX_IXGET || op == PNX_IXGETW || op == PNX_IXHAS || op == PNX_IXHASW) &&
                               st->globals[global].key_is_str) ||
                              ((op == PNX_IXGETS || op == PNX_IXGETSW || op == PNX_IXHASS || op == PNX_IXHASSW) &&
                               !st->globals[global].key_is_str)))
                return "code: key of the wrong kind for this index";
        }
        if (sorts) { // RFC-0030: what is sorted, by what, and room for it in the work area
            const char *bad = sort_check(st, code, i, heads);
            if (bad)
                return bad;
        }
        if (info.second == PNX_X_FIELD && !sorts) {
            const uint32_t offset = (x >> 12) & 0xfffu, extra = x >> 24;
            const bool is_text = op == PNX_FGETS || op == PNX_FSETS;
            if (!is_text && extra >= PNX_W_COUNT)
                return "code: unknown field width";
            if (offset + (is_text ? 1u + extra : width_bytes[extra]) > (selected ? sel_elem : st->globals[global].elem_bytes))
                return "code: field outside its record";
        }
        const uint32_t wcode = op == PNX_SGET ? c : b; // a width, or varint; big-endian on a width
        if (((op == PNX_BPUT || op == PNX_BPUTW || op == PNX_SGET) &&
             (wcode & ~(PNX_W_BE | 7u) || (wcode & 7u) > PNX_W_VARINT || wcode == (PNX_W_VARINT | PNX_W_BE))) ||
            ((op == PNX_BPUTS || op == PNX_BPUTSW) && b > 1) || (op == PNX_SGETS && c > 1))
            return "code: unknown width";
        if (((op == PNX_BENC || op == PNX_BENCW) && b >= PNX_ENC_COUNT) || (op == PNX_SHASH && c >= PNX_HASH_COUNT))
            return "code: unknown encoding or hash";
        if (((op == PNX_JPUTI || op == PNX_JPUTIW) && (b == 0 || b == PNX_JSON_KEY || b == PNX_JSON_STRING ||
                                                       (b >= PNX_JSON_KINDS && (b < PNX_JSON_DEC || b > PNX_JSON_DEC + PNX_DEC_FLOAT)))) ||
            ((op == PNX_JPUTS || op == PNX_JPUTSW) && b != PNX_JSON_KEY && b != PNX_JSON_STRING) ||
            ((op == PNX_CPUTI || op == PNX_CPUTIW) && b > 3 + PNX_DEC_FLOAT) || ((op == PNX_CPUTS || op == PNX_CPUTSW) && b != 0) ||
            (op == PNX_CNEXT && c > 2) || (op == PNX_FITW && c >= PNX_W_COUNT))
            return "code: unknown kind of a json or csv instruction";
        if (((op == PNX_RCATD || op == PNX_STODEC) && c > 18 && c != PNX_DEC_FLOAT &&
             !(op == PNX_RCATD && c >= PNX_DEC_FIXED && c <= PNX_DEC_FIXED + 18)) || (op == PNX_ARGPUTD && c > 18) ||
            (op == PNX_DRESC && (c == 0 || c > 18)))
            return "code: a decimal scale outside 0 to 18";
        if ((op == PNX_ARGHEAD && (b == 0 || b > 64)) || (op == PNX_ARGPUTI && (c != 1 && c != 2 && c != 5)))
            return "code: an args instruction with a count or a kind that is not one";
        if ((op == PNX_NARITH && ((x & 0xffu) >= PNX_NA_COUNT || (x >> 8) >= PNX_W_COUNT)) ||
            (op == PNX_NCHK && ((x & 0xffu) >= PNX_NC_COUNT || (x >> 8) >= PNX_W_COUNT)) ||
            (op == PNX_NUN && ((x & 0xffu) >= PNX_NU_COUNT || (x >> 8) >= PNX_W_COUNT)))
            return "code: unknown operation or width of a narrow instruction";
        if ((op == PNX_FLOP && x >= PNX_FL_COUNT) || (op == PNX_FLUN && x >= PNX_FU_COUNT))
            return "code: unknown operation of a float instruction";
        { // an instruction of a standard module this build leaves out (D0122)
            const uint32_t m =
                op == PNX_XMATCH || op == PNX_XCUT || op == PNX_XNEXT || op == PNX_XSPLIT || op == PNX_XCAPI ||
                        op == PNX_XSTEP || op == PNX_XREPL || op == PNX_XCOMP ? 7
                : op == PNX_JNEXT || op == PNX_JSKIP || op == PNX_JPUTI || op == PNX_JPUTIW || op == PNX_JPUTS ||
                        op == PNX_JPUTSW ? 8
                : op == PNX_CNEXT || op == PNX_CPUTI || op == PNX_CPUTIW || op == PNX_CPUTS || op == PNX_CPUTSW ? 9
                : op == PNX_SHEET || op == PNX_SHEETF || op == PNX_SHEETR || op == PNX_SHEETRF ? 10
                : (op == PNX_TXT || op == PNX_TXTF || op == PNX_TXTW || op == PNX_TXTWF) && c < PNX_TXW_COUNT
                        ? pnx_txwords[c].module : 0;
            if (m && !pnx_module_built(m))
                return m == 7 ? "code: an instruction of rex, which this build leaves out"
                     : m == 9 ? "code: an instruction of csv, which this build leaves out"
                     : m == 10 ? "code: an instruction of sheet, which this build leaves out"
                     : m == 11 ? "code: an instruction of toml, which this build leaves out"
                     : m == 12 ? "code: an instruction of md, which this build leaves out"
                               : "code: an instruction of json, which this build leaves out";
        }
        if (info.second == PNX_X_SREG && x >= word->str_cells)
            return "code: register outside the window";
        { // string registers an instruction changes in place, or more than one it writes, are all
          // different from its other string registers: the instruction keeps pointers into them
            uint32_t regs[4], n = 0, changes = 0;
            bool     in_place = false;
            const uint32_t kinds[3] = {info.a, info.b, info.c}, values[3] = {a, b, c};
            for (unsigned k = 0; k < 3; ++k) {
                if (kinds[k] != PNX_K_S)
                    continue;
                regs[n++] = values[k];
                changes += info.roles[k] == 'w' || info.roles[k] == 'm';
                in_place = in_place || info.roles[k] == 'm';
            }
            if (info.second == PNX_X_SREG)
                regs[n++] = x;
            for (uint32_t p = 0; (in_place || changes > 1) && p < n; ++p) {
                for (uint32_t q = p + 1; q < n; ++q) {
                    if (regs[p] == regs[q])
                        return "code: an instruction that changes a string register names it twice";
                }
            }
        }

        if (info.second == PNX_X_WORD) {
            if (x >= head->n_words)
                return "code: call of a word outside the table";
            if (op == PNX_CALL)
                fails = st->word_counts[x].fails;
            else if (st->word_counts[x].fails != counts.fails)
                return "code: tail call between a failing and a non-failing word";
            // the callee's results are this word's: what it leaves unwritten would be read as a result
            else if (st->word_counts[x].int_results != counts.int_results ||
                     st->word_counts[x].str_results != counts.str_results)
                return "code: tail call to a word with other results";
        }
        if (info.second == PNX_X_COUNTS) { // a call through a register: its arguments and results fit the window
            fails = x >> 31 != 0;
            const uint32_t ia = x & 0xffu, sa = (x >> 8) & 0xffu, ir = (x >> 16) & 0xffu, sr = (x >> 24) & 0x7fu;
            if (a + (ia > ir ? ia : ir) > word->int_cells || b + (sa > sr ? sa : sr) > word->str_cells)
                return "code: call outside the window";
        }
        if (info.second == PNX_X_IMPORT) {
            if (x >= head->n_imports)
                return "code: host word outside the table";
            const pnx_counts hc = st->imports[x]->counts;
            if (hc.fails != (op == PNX_HCALLF))
                return "code: host call does not match the word's `or fail`";
            if (a + hc.int_args + hc.int_results > word->int_cells ||
                b + hc.str_args + hc.str_results > word->str_cells)
                return "code: host call outside the window";
        }
        // success skips the failure word (one code word): something must follow it in the word
        if (fails && (next + 1 >= range.end || !is_failure_word(code[next] & 0xffu)))
            return "code: no failure word after an operation that can fail, or nothing after it";
        if ((op == PNX_RETOK || op == PNX_RETF || op == PNX_FAIL || op == PNX_FAILR) && !counts.fails)
            return "code: failure return in a word without `or fail`";
        if (op == PNX_RET && counts.fails)
            return "code: plain return in a word with `or fail`";
        i = next;
    }
    return NULL;
}

// ---- which registers hold a value ----------------------------------------------------------
//
// The second check of a word (RFC-0013 S6): on every path, a register is written before it is
// read. Without it a word could read a string cell left by an earlier run, whose bytes may be
// gone. What a call leaves above its results is not a value either: the callee's window was
// there.

typedef struct regset {
    uint64_t i[4], s[4];
} regset;

static bool set_has(const uint64_t *set, uint32_t from, uint32_t count) {
    for (uint32_t k = from; k < from + count; ++k) {
        if (k > 255 || !(set[k >> 6] >> (k & 63u) & 1u))
            return false;
    }
    return true;
}
static void set_put(uint64_t *set, uint32_t from, uint32_t count) {
    for (uint32_t k = from; k < from + count && k < 256; ++k)
        set[k >> 6] |= (uint64_t)1 << (k & 63u);
}
static void set_cut(uint64_t *set, uint32_t from) { // nothing from `from` up holds a value
    for (uint32_t k = from; k < 256; ++k)
        set[k >> 6] &= ~((uint64_t)1 << (k & 63u));
}
// What holds a value on both ways into an instruction. True when `into` lost something.
static bool set_meet(regset *into, const regset *from) {
    bool changed = false;
    for (unsigned k = 0; k < 4; ++k) {
        const uint64_t i = into->i[k] & from->i[k], s = into->s[k] & from->s[k];
        changed = changed || i != into->i[k] || s != into->s[k];
        into->i[k] = i;
        into->s[k] = s;
    }
    return changed;
}

// The work of check_flow for one instruction: what reaches it narrows what reaches the places it
// goes on to; a place that narrowed and is not waiting to be looked at again is put on the list.
// In the judging pass (`last`), a read of a register that may hold no value is the verdict.
static const char *flow_step(const pinax_state *st, pnx_counts counts, span range, regset *in, uint32_t i, bool last,
                             uint32_t *queue, uint8_t *queued, uint32_t *n_queue) {
    const uint32_t *code = st->code;
#define MEET(at, set)                                                                              \
    do {                                                                                           \
        const uint32_t at_ = (uint32_t)(at);                                                       \
        if (set_meet(&in[at_], (set)) && !queued[at_]) {                                           \
            queued[at_] = 1;                                                                       \
            queue[(*n_queue)++] = at_;                                                             \
        }                                                                                          \
    } while (0)
    const uint32_t w = code[i], op = w & 0xffu;
    const pnx_opinfo info = opinfo[op];
    const uint32_t reg[3] = {(w >> 8) & 0xffu, (w >> 16) & 0xffu, w >> 24};
    const uint8_t kind[3] = {info.a, info.b, info.c};
    const uint32_t next = i + (info.second ? 2u : 1u);
    const uint32_t x = info.second ? code[i + 1] : 0;
    regset now = in[i - range.begin], failed;
    bool fails = info.fails, reads = true, falls = true;
    int64_t target = -1;

    const char *role = info.roles; // of each of A, B, C: r, w, m, or - for what names no register
    for (unsigned k = 0; k < 3; ++k) { // what it reads holds a value
        if (role[k] == 'r' || role[k] == 'm')
            reads = reads && set_has(kind[k] == PNX_K_I ? now.i : now.s, reg[k], 1);
    }
    if (info.second == PNX_X_SREG)
        reads = reads && x < 256 && set_has(now.s, x, 1);
    const bool sheet = op == PNX_SHEET || op == PNX_SHEETF || op == PNX_SHEETR || op == PNX_SHEETRF;
    uint32_t   sh_ni = 0, sh_ri = 0;
    bool       sh_si = false, sh_sr = false;
    if (sheet) {
        pnx_sheet_regs(&pnx_shwords[reg[2] < PNX_SHW_COUNT ? reg[2] : 0], &sh_ni, &sh_ri, &sh_si, &sh_sr);
        reads = reads && set_has(now.i, reg[0], sh_ni) && (!sh_si || set_has(now.s, reg[1], 1));
    }
    const bool text = op == PNX_TXT || op == PNX_TXTF || op == PNX_TXTW || op == PNX_TXTWF;
    uint32_t   tx_ni = 0, tx_ri = 0, tx_si = 0, tx_so = 0;
    if (text) {
        pnx_text_regs(&pnx_txwords[reg[2] < PNX_TXW_COUNT ? reg[2] : 0], &tx_ni, &tx_ri, &tx_si, &tx_so);
        reads = reads && set_has(now.i, reg[0], tx_ni) && set_has(now.s, reg[1], tx_si);
    }
    const bool lmod = op == PNX_LMOD;
    uint32_t   lm_ni = 0, lm_ri = 0;
    bool       lm_si = false, lm_so = false;
    if (lmod) {
        const uint32_t lkind = (x & 0xffffu) == PNX_GSELECTED ? (code[i - 2] >> 16) & 0xffu : st->globals[x & 0xffffu].kind;
        pnx_lmod_regs(reg[2], !(reg[2] & PNX_LM_TEXT) && (lkind == PNX_G_ROWS || lkind == PNX_G_TABLE), !(x >> 16), &lm_ni, &lm_ri,
                      &lm_si, &lm_so);
        reads = reads && set_has(now.i, reg[0], lm_ni) && (!lm_si || set_has(now.s, reg[1], 1));
    }
    pnx_counts callee = {0};
    uint32_t ibase = reg[0], sbase = reg[1];
    const bool calls = op == PNX_CALL || op == PNX_CALLR, hosts = op == PNX_HCALL || op == PNX_HCALLF;
    if (op == PNX_CALL || op == PNX_TCALL) {
        callee = st->word_counts[x];
    } else if (op == PNX_CALLR) {
        callee = (pnx_counts){(uint8_t)x, (uint8_t)(x >> 8), (uint8_t)(x >> 16), (uint8_t)((x >> 24) & 0x7fu),
                              x >> 31 != 0, false};
    } else if (hosts) {
        callee = st->imports[x]->counts;
    }
    if (op == PNX_TCALL)
        ibase = sbase = 0;
    if (calls || hosts || op == PNX_TCALL)
        reads = reads && set_has(now.i, ibase, callee.int_args) && set_has(now.s, sbase, callee.str_args);
    if (op == PNX_RET || op == PNX_RETOK)
        reads = set_has(now.i, 0, counts.int_results) && set_has(now.s, 0, counts.str_results);
    if (!reads && last)
        return "code: a register is read before it is written";

    failed = now; // on the way where the operation fails nothing was written
    if (calls) { // the callee's window lay over everything from its arguments up
        set_cut(now.i, ibase);
        set_cut(now.s, sbase);
        failed = now;
        set_put(now.i, ibase, callee.int_results);
        set_put(now.s, sbase, callee.str_results);
        fails = callee.fails;
    } else if (hosts) { // results follow the arguments; a word run from the host word lies above
        set_cut(now.i, ibase + callee.int_args);
        set_cut(now.s, sbase + callee.str_args);
        failed = now;
        set_put(now.i, ibase + callee.int_args, callee.int_results);
        set_put(now.s, sbase + callee.str_args, callee.str_results);
    } else if (sheet) {
        set_put(now.i, reg[0], sh_ri);
        if (sh_sr)
            set_put(now.s, reg[1], 1);
    } else if (lmod) {
        set_put(now.i, reg[0], lm_ri);
        if (lm_so)
            set_put(now.s, reg[1], 1);
    } else if (text) {
        set_put(now.i, reg[0], tx_ri);
        set_put(now.s, reg[1], tx_so);
    } else {
        for (unsigned k = 0; k < 3; ++k) {
            if (role[k] == 'w')
                set_put(kind[k] == PNX_K_I ? now.i : now.s, reg[k], 1);
        }
    }

    switch (op) {
    case PNX_JMP: target = (int64_t)i + 1 + ((int32_t)w >> 8); falls = false; break;
    case PNX_RET: case PNX_RETOK: case PNX_RETF: case PNX_FAIL: case PNX_FAILR: case PNX_FAULT:
    case PNX_TCALL: falls = false; break;
    default:
        if (info.shape == PNX_F_ABC && info.c == PNX_K_J)
            target = (int64_t)i + 1 + (int8_t)reg[2];
        else if (info.shape == PNX_F_ABC && info.second == PNX_X_JUMP)
            target = (int64_t)i + 2 + (int32_t)code[i + 1];
        break;
    }
    // the shape check has seen that every way on stays inside the word
    if (target >= 0)
        MEET(target - range.begin, &now);
    if (falls && fails) { // the failure word comes next; success skips it
        MEET(next - range.begin, &failed);
        if (next + 1 < range.end)
            MEET(next + 1 - range.begin, &now);
    } else if (falls && next < range.end) {
        MEET(next - range.begin, &now);
    }
    return NULL;
#undef MEET
}

// Checked after the shape: on every way to an instruction, the registers it reads hold a value.
// Each place is looked at when something that reaches it narrowed (a worklist: each narrowing
// takes a bit away, so the work is bounded by the bits, not by rounds over the word; BACKLOGS
// R17), then once more in order to judge. `work` holds a set for each code word, then a list
// of places and a flag for each.
static const char *check_flow(const pinax_state *st, uint32_t index, span range, regset *in) {
    const pnx_counts counts = st->word_counts[index];
    const uint32_t *code = st->code;
    const uint32_t n = range.end - range.begin;
    uint32_t *queue = (uint32_t *)(void *)(in + n);
    uint8_t  *queued = (uint8_t *)(void *)(queue + n);
    __builtin_memset(in, 0xff, (size_t)n * sizeof *in); // nothing known yet: every way in may narrow it
    __builtin_memset(&in[0], 0, sizeof in[0]);
    __builtin_memset(queued, 0, n);
    set_put(in[0].i, 0, counts.int_args);
    set_put(in[0].s, 0, counts.str_args);
    uint32_t n_queue = 0;
    for (uint32_t i = range.begin; i < range.end;) { // every place once, in order: the list is taken from its end
        queue[n_queue++] = i - range.begin;
        i += opinfo[code[i] & 0xffu].second ? 2u : 1u;
    }
    for (uint32_t k = 0; k < n_queue / 2; ++k) {
        const uint32_t t = queue[k];
        queue[k] = queue[n_queue - 1 - k];
        queue[n_queue - 1 - k] = t;
    }
    for (uint32_t k = 0; k < n_queue; ++k)
        queued[queue[k]] = 1;
    while (n_queue) {
        const uint32_t at = queue[--n_queue];
        queued[at] = 0;
        (void)flow_step(st, counts, range, in, at + range.begin, false, queue, queued, &n_queue);
    }
    for (uint32_t i = range.begin; i < range.end;) {
        const char *why = flow_step(st, counts, range, in, i, true, queue, queued, &n_queue);
        if (why)
            return why;
        i += opinfo[code[i] & 0xffu].second ? 2u : 1u;
    }
    return NULL;
}

// ---- which checks cannot fire (RFC-0023) ----------------------------------------------------
//
// A third pass over each word, after the two checks: it proves, where it can, that a run-time
// check cannot fire. An index a counter keeps below an array's capacity, a row checked a moment
// ago on the same table, an add of two values known to be small. The proofs change nothing
// that runs: they are a byte per instruction (`st->proven`, the reason) that `pnx see --checks`
// lists and that a C exporter would read to leave the check out. A wrong proof would be a
// check dropped, so the facts here only narrow, a call or a task switch forgets what it could
// have changed, and the PINAX_CHECK_PROOFS build stops the program when a proven check fires.
//
// Facts: a register's value lies in [lo, hi]; a register passed the index check of a global (it
// is below the length as it was then); a register passed the row check of a table (and, for a
// pool, the generation). A place keeps at most FACTS_MAX of them, and only the places where
// ways join (the first instruction of a block) keep them between visits; inside a block they
// are carried along. The worklist is over blocks; at a join a fact that is not on both ways is
// dropped and a range only widens, twice at most per end before it becomes the whole int, so
// every block is visited a bounded number of times. The judging pass then reads the proofs off
// the settled facts.

#define OP_A(w) (((w) >> 8) & 0xffu)
#define OP_B(w) (((w) >> 16) & 0xffu)
#define OP_C(w) ((w) >> 24)
#define OP_BX(w) ((w) >> 16)
#define OP_SBX(w) ((int32_t)(int16_t)((w) >> 16))
#define OP_SB(w) ((int32_t)(int8_t)(((w) >> 16) & 0xffu))
#define OP_SC(w) ((int32_t)(int8_t)((w) >> 24))
#define OP_SAX(w) ((int32_t)(w) >> 8)

enum { FACT_RANGE = 1, FACT_INDEX, FACT_ROW };
typedef struct fact {
    uint8_t  reg, kind, grew_lo, grew_hi;
    uint16_t global; // FACT_INDEX, FACT_ROW
    int64_t  lo, hi; // FACT_RANGE
} fact;
enum { FACTS_MAX = 16 };
typedef struct facts {
    uint32_t n;
    fact     f[FACTS_MAX];
} facts;

static fact *fact_find(facts *fs, uint32_t reg, uint32_t kind, uint32_t global) {
    for (uint32_t k = 0; k < fs->n; ++k) {
        fact *f = &fs->f[k];
        if (f->reg == reg && f->kind == kind && (kind == FACT_RANGE || f->global == global))
            return f;
    }
    return NULL;
}
static void fact_remove(facts *fs, uint32_t k) {
    for (; k + 1 < fs->n; ++k)
        fs->f[k] = fs->f[k + 1];
    --fs->n;
}
static void facts_drop_reg(facts *fs, uint32_t reg) { // the register is written: nothing is known of it
    for (uint32_t k = 0; k < fs->n;) {
        if (fs->f[k].reg == reg)
            fact_remove(fs, k);
        else
            ++k;
    }
}
static void facts_drop_from(facts *fs, uint32_t reg) { // a callee's window lay over these registers
    for (uint32_t k = 0; k < fs->n;) {
        if (fs->f[k].reg >= reg)
            fact_remove(fs, k);
        else
            ++k;
    }
}
static void facts_drop_passed(facts *fs) { // a collection may have changed, or another task ran
    for (uint32_t k = 0; k < fs->n;) {
        if (fs->f[k].kind != FACT_RANGE)
            fact_remove(fs, k);
        else
            ++k;
    }
}
static void fact_put(facts *fs, fact f) {
    fact *old = fact_find(fs, f.reg, f.kind, f.global);
    if (old) {
        *old = f;
        return;
    }
    if (fs->n == FACTS_MAX) // the oldest goes: a proof lost, never one gained
        fact_remove(fs, 0);
    fs->f[fs->n++] = f;
}
// The range of a register: the whole int when nothing is known (then false).
static bool range_of(facts *fs, uint32_t reg, int64_t *lo, int64_t *hi) {
    const fact *f = fact_find(fs, reg, FACT_RANGE, 0);
    *lo = f ? f->lo : INT64_MIN;
    *hi = f ? f->hi : INT64_MAX;
    return f != NULL;
}
static void put_range(facts *fs, uint32_t reg, int64_t lo, int64_t hi) {
    if (lo == INT64_MIN && hi == INT64_MAX) {
        fact *f = fact_find(fs, reg, FACT_RANGE, 0);
        if (f)
            fact_remove(fs, (uint32_t)(f - fs->f));
        return;
    }
    fact_put(fs, (fact){(uint8_t)reg, FACT_RANGE, 0, 0, 0, lo, hi});
}
// What a way says of a register: its range meets [lo, hi]. A way that cannot be taken (the meet
// is empty) is left as it is.
static void narrow(facts *fs, uint32_t reg, int64_t lo, int64_t hi) {
    int64_t a, b;
    (void)range_of(fs, reg, &a, &b);
    a = a > lo ? a : lo;
    b = b < hi ? b : hi;
    if (a <= b)
        put_range(fs, reg, a, b);
}
// What holds on both ways into a place: a fact that one way lacks goes, a range widens. True
// when something changed.
static bool facts_meet(facts *into, facts *from) {
    bool changed = false;
    for (uint32_t k = 0; k < into->n;) {
        fact       *a = &into->f[k];
        const fact *b = fact_find(from, a->reg, a->kind, a->global);
        if (!b) {
            fact_remove(into, k);
            changed = true;
            continue;
        }
        if (a->kind == FACT_RANGE) {
            if (b->lo < a->lo) {
                a->lo = ++a->grew_lo >= 2 ? INT64_MIN : b->lo;
                changed = true;
            }
            if (b->hi > a->hi) {
                a->hi = ++a->grew_hi >= 2 ? INT64_MAX : b->hi;
                changed = true;
            }
            if (a->lo == INT64_MIN && a->hi == INT64_MAX) {
                fact_remove(into, k);
                continue;
            }
        }
        ++k;
    }
    return changed;
}

// [lo, hi] of a sum, difference or product of two ranges, clamped to the int; `over` is set
// when a clamp happened (the operation can overflow for some values in the ranges).
static int64_t clamp_add(int64_t a, int64_t b, bool *over) {
    int64_t r;
    if (!ckd_add(&r, a, b))
        return r;
    *over = true;
    return b > 0 ? INT64_MAX : INT64_MIN;
}
static int64_t clamp_sub(int64_t a, int64_t b, bool *over) {
    int64_t r;
    if (!ckd_sub(&r, a, b))
        return r;
    *over = true;
    return b < 0 ? INT64_MAX : INT64_MIN;
}
static void range_mul(int64_t alo, int64_t ahi, int64_t blo, int64_t bhi, int64_t *lo, int64_t *hi, bool *over) {
    const int64_t xs[4][2] = {{alo, blo}, {alo, bhi}, {ahi, blo}, {ahi, bhi}};
    *lo = INT64_MAX;
    *hi = INT64_MIN;
    for (unsigned k = 0; k < 4; ++k) {
        int64_t r;
        if (ckd_mul(&r, xs[k][0], xs[k][1])) {
            *over = true;
            *lo = INT64_MIN;
            *hi = INT64_MAX;
            return;
        }
        *lo = r < *lo ? r : *lo;
        *hi = r > *hi ? r : *hi;
    }
}

// The instructions whose run-time check the pass can prove away.
bool pnx_checked_op(uint32_t op) {
    switch (op) {
    case PNX_AGET: case PNX_ASET: case PNX_ROW: case PNX_AGETW: case PNX_ASETW: case PNX_ROWW:
    case PNX_FGET: case PNX_FSET: case PNX_FGETS: case PNX_FSETS:
    case PNX_ADD: case PNX_SUB: case PNX_MUL: case PNX_NEG: case PNX_ADDI: case PNX_MULI: return true;
    default: return false;
    }
}

const char *pnx_proven_text(uint8_t reason) {
    switch (reason) {
    case PNX_PROVEN_INDEX: return "the index lies below the capacity of the array";
    case PNX_PROVEN_INDEX_AGAIN: return "the index passed this collection's check before";
    case PNX_PROVEN_ROW: return "the row lies within the table";
    case PNX_PROVEN_ROW_AGAIN: return "the row passed this table's check before";
    case PNX_PROVEN_NO_OVERFLOW: return "the operands are in ranges whose result fits";
    default: return "";
    }
}

// What one instruction does to the facts. On return `now` holds on the way that falls through
// (the success way of an instruction that can fail), `alt` on the other way: where a branch
// jumps, or the failure word. `target` is where a jump goes, -1 when it does not jump. In the
// judging pass the proof found is written to st->proven.
static void prove_step(pinax_state *st, span range, uint32_t i, facts *now, facts *alt, int64_t *target, bool *falls,
                       bool *fails, bool judge) {
    const uint32_t  *code = st->code;
    const uint32_t   w = code[i], op = w & 0xffu;
    const pnx_opinfo info = opinfo[op];
    const uint32_t   a = OP_A(w), b = OP_B(w), c = OP_C(w), x = info.second ? code[i + 1] : 0;
    uint8_t          proof = PNX_PROVEN_NONE;
    *target = -1;
    *falls = true;
    *fails = info.fails;
    *alt = *now;

    // the global an instruction names (not one a GSEL chose: of that nothing is known here)
    uint32_t gi = UINT32_MAX;
    switch (op) {
    case PNX_AGET: case PNX_ASET: case PNX_ROW: gi = c; break;
    case PNX_AGETW: case PNX_ASETW: case PNX_ROWW: gi = x; break;
    case PNX_FGET: case PNX_FSET: case PNX_FGETS: case PNX_FSETS: gi = x & 0xfffu; break;
    case PNX_GLEN: case PNX_GCAP: gi = OP_BX(w); break;
    default: break;
    }
    const pnx_global *g = gi < st->head->n_globals ? &st->globals[gi] : NULL;
    // an array is always full, a table too; a shared one reads as empty until it is given
    const bool full = g && !g->shared && (g->kind == PNX_G_ARRAY || g->kind == PNX_G_TABLE);
    int64_t lo, hi;

    switch (op) {
    case PNX_MOVI: {
        if (a != b) {
            facts copy = *now;
            facts_drop_reg(now, a);
            for (uint32_t k = 0; k < copy.n; ++k) {
                if (copy.f[k].reg == b) {
                    fact f = copy.f[k];
                    f.reg = (uint8_t)a;
                    fact_put(now, f);
                }
            }
        }
        break;
    }
    case PNX_LOADI:
        facts_drop_reg(now, a);
        put_range(now, a, OP_SBX(w), OP_SBX(w));
        break;
    case PNX_LOADK:
        facts_drop_reg(now, a);
        put_range(now, a, st->iconst[OP_BX(w)], st->iconst[OP_BX(w)]);
        break;
    case PNX_ADD: case PNX_SUB: case PNX_MUL: case PNX_ADDI: case PNX_MULI: case PNX_NEG: {
        int64_t blo, bhi, clo, chi, rlo, rhi;
        bool    over = false;
        const bool bk = range_of(now, b, &blo, &bhi);
        bool       ck;
        if (op == PNX_ADDI || op == PNX_MULI) {
            clo = chi = OP_SC(w);
            ck = true;
        } else if (op == PNX_NEG) {
            clo = chi = 0;
            ck = true;
        } else {
            ck = range_of(now, c, &clo, &chi);
        }
        if (op == PNX_ADD || op == PNX_ADDI) {
            rlo = clamp_add(blo, clo, &over);
            rhi = clamp_add(bhi, chi, &over);
        } else if (op == PNX_SUB) {
            rlo = clamp_sub(blo, chi, &over);
            rhi = clamp_sub(bhi, clo, &over);
        } else if (op == PNX_NEG) { // 0 - b
            rlo = clamp_sub(0, bhi, &over);
            rhi = clamp_sub(0, blo, &over);
        } else {
            range_mul(blo, bhi, clo, chi, &rlo, &rhi, &over);
        }
        if (bk && ck && !over)
            proof = PNX_PROVEN_NO_OVERFLOW;
        facts_drop_reg(now, a); // on the success way the result is in the clamped range
        put_range(now, a, rlo, rhi);
        break;
    }
    case PNX_GLEN: case PNX_GCAP:
        facts_drop_reg(now, a);
        if (g && !g->shared)
            put_range(now, a, op == PNX_GCAP || full ? g->capacity : 0, g->capacity);
        break;
    case PNX_AGET: case PNX_ASET: case PNX_ROW: case PNX_AGETW: case PNX_ASETW: case PNX_ROWW: {
        const bool writes = op != PNX_ASET && op != PNX_ASETW;
        if (g) {
            (void)range_of(now, b, &lo, &hi);
            if (full && lo >= 0 && hi < (int64_t)g->capacity)
                proof = PNX_PROVEN_INDEX;
            else if (fact_find(now, b, FACT_INDEX, gi))
                proof = PNX_PROVEN_INDEX_AGAIN;
            narrow(now, b, 0, (int64_t)g->capacity - 1); // on the success way: below the length
            fact_put(now, (fact){(uint8_t)b, FACT_INDEX, 0, 0, (uint16_t)gi, 0, 0});
        }
        if (writes) {
            const bool known = g && range_of(now, b, &lo, &hi);
            facts_drop_reg(now, a);
            if (op == PNX_ROW || op == PNX_ROWW) { // the row is the index plus one
                if (g) {
                    if (known) { // a mutated container leaves the index unbounded above: clamped, not wrapped
                        bool over = false;
                        put_range(now, a, clamp_add(lo, 1, &over), clamp_add(hi, 1, &over));
                    }
                    fact_put(now, (fact){(uint8_t)a, FACT_ROW, 0, 0, (uint16_t)gi, 0, 0});
                }
            }
        }
        break;
    }
    case PNX_FGET: case PNX_FSET: case PNX_FGETS: case PNX_FSETS: {
        if (g) {
            if (fact_find(now, b, FACT_ROW, gi)) {
                proof = PNX_PROVEN_ROW_AGAIN;
            } else if (full && range_of(now, b, &lo, &hi) && lo >= 1 && hi <= (int64_t)g->capacity) {
                proof = PNX_PROVEN_ROW;
            }
            fact_put(now, (fact){(uint8_t)b, FACT_ROW, 0, 0, (uint16_t)gi, 0, 0});
            if (g->kind != PNX_G_POOL) // a pool's row carries its generation above the slot
                narrow(now, b, 1, (int64_t)g->capacity);
        }
        if (op == PNX_FGET)
            facts_drop_reg(now, a);
        break;
    }
    case PNX_JEQ: case PNX_JNE: case PNX_JLT: case PNX_JLE: case PNX_JEQI: case PNX_JNEI: case PNX_JLTI: case PNX_JGEI:
    case PNX_JEQF: case PNX_JNEF: case PNX_JLTF: case PNX_JLEF: case PNX_JEQIF: case PNX_JNEIF: case PNX_JLTIF: case PNX_JGEIF: {
        const uint32_t bop = far_base(op);
        *target = bop != op ? (int64_t)i + 2 + (int32_t)x : (int64_t)i + 1 + (int8_t)c;
        const bool imm = info.b == PNX_K_IMM;
        int64_t alo, ahi, blo, bhi;
        (void)range_of(now, a, &alo, &ahi);
        if (imm)
            blo = bhi = OP_SB(w);
        else
            (void)range_of(now, b, &blo, &bhi);
        // `alt` is the way the jump takes, `now` the way that falls through
        const bool lt = bop == PNX_JLT || bop == PNX_JLTI, le = bop == PNX_JLE;
        const bool eq = bop == PNX_JEQ || bop == PNX_JEQI, ne = bop == PNX_JNE || bop == PNX_JNEI, ge = bop == PNX_JGEI;
        facts *below = lt || le ? alt : ge ? now : NULL; // where a < b (lt), a <= b (le), a < b (ge falls)
        facts *above = lt || le ? now : ge ? alt : NULL; // where a >= b (lt), a > b (le), a >= b (ge jumps)
        const bool strict_below = lt || ge, strict_above = le; // a < b (lt, ge falls); a > b (le falls)
        if (below) {
            if (bhi > INT64_MIN || !strict_below)
                narrow(below, a, INT64_MIN, strict_below ? bhi - 1 : bhi);
            if (!imm && (alo < INT64_MAX || !strict_below))
                narrow(below, b, strict_below ? alo + 1 : alo, INT64_MAX);
        }
        if (above) {
            if (blo < INT64_MAX || !strict_above)
                narrow(above, a, strict_above ? blo + 1 : blo, INT64_MAX);
            if (!imm && (ahi > INT64_MIN || !strict_above))
                narrow(above, b, INT64_MIN, strict_above ? ahi - 1 : ahi);
        }
        facts *same = eq ? alt : ne ? now : NULL;
        if (same) {
            narrow(same, a, blo, bhi);
            if (!imm)
                narrow(same, b, alo, ahi);
        }
        break;
    }
    case PNX_JMP:
        *target = (int64_t)i + 1 + OP_SAX(w);
        *falls = false;
        break;
    case PNX_RET: case PNX_RETOK: case PNX_RETF: case PNX_FAIL: case PNX_FAILR: case PNX_FAULT: case PNX_TCALL:
        *falls = false;
        break;
    case PNX_SHEET: case PNX_SHEETF: case PNX_SHEETR: case PNX_SHEETRF: // registers from A change; the sheet may change
    case PNX_TXT: case PNX_TXTF: case PNX_TXTW: case PNX_TXTWF: // the buffer a text word writes may change
    case PNX_LMOD: // the collection changes, and registers from A
    case PNX_CALL: case PNX_CALLR: case PNX_HCALL: case PNX_HCALLF: // the callee may change any collection
        facts_drop_passed(now);
        facts_drop_from(now, a);
        *alt = *now;
        break;
    case PNX_CHECK: case PNX_TYIELD: // another task, or the host between two runs, may change a collection
        facts_drop_passed(now);
        *alt = *now;
        break;
    default: {
        const uint32_t reg[3] = {a, b, c};
        const uint8_t  kind[3] = {info.a, info.b, info.c};
        for (unsigned k = 0; k < 3; ++k) {
            if (kind[k] == PNX_K_I && (info.roles[k] == 'w' || info.roles[k] == 'm'))
                facts_drop_reg(now, reg[k]);
        }
        // one that names a global and may change it (or a task), or one this pass does not know
        if (info.shape == PNX_F_GLOBAL || info.a == PNX_K_G || info.b == PNX_K_G || info.c == PNX_K_G ||
            info.second == PNX_X_GLOBAL || info.second == PNX_X_FIELD || info.second == PNX_X_WORD ||
            info.second == PNX_X_IMPORT || info.second == PNX_X_COUNTS)
            facts_drop_passed(now);
        break;
    }
    }
    if (*target >= 0 && *target < range.begin) // the shape check allows no such jump; keep the index sound
        *target = -1;
    if (judge && pnx_checked_op(op)) {
        st->proven[i] = proof;
        if (info.second) // marked as the second word, so a fault's pc finds the instruction
            st->proven[i + 1] = proof == PNX_PROVEN_NONE ? PNX_PROVEN_NONE : (uint8_t)(proof | 0x80u);
    }
}

// What holds on either of two ways into a place, without the widening of facts_meet: the
// narrowing rounds of prove_word use it, where ranges may shrink again.
static void facts_join(facts *into, facts *from) {
    for (uint32_t k = 0; k < into->n;) {
        fact       *a = &into->f[k];
        const fact *b = fact_find(from, a->reg, a->kind, a->global);
        if (!b) {
            fact_remove(into, k);
            continue;
        }
        if (a->kind == FACT_RANGE) {
            a->lo = b->lo < a->lo ? b->lo : a->lo;
            a->hi = b->hi > a->hi ? b->hi : a->hi;
            if (a->lo == INT64_MIN && a->hi == INT64_MAX) {
                fact_remove(into, k);
                continue;
            }
        }
        ++k;
    }
}

// The facts of block `b` carried through its instructions. What leaves it goes out along at
// most two edges: `to` the blocks, `out` the facts on each. In the judging pass the proofs are
// written instead and no edge is reported.
typedef struct edges {
    uint32_t n, to[2];
    facts    out[2];
} edges;
static void prove_block(pinax_state *st, span range, const uint8_t *leader, const uint32_t *block_of,
                        const uint32_t *start_of, const facts *in, uint32_t b, bool judge, edges *e) {
    const uint32_t *code = st->code;
    facts           now = in[b], alt;
    uint32_t        i = start_of[b];
    e->n = 0;
    for (;;) {
        const uint32_t next = i + (opinfo[code[i] & 0xffu].second ? 2u : 1u);
        int64_t        target;
        bool           falls, fails;
        prove_step(st, range, i, &now, &alt, &target, &falls, &fails, judge);
        const bool last = next >= range.end || leader[next - range.begin] || target >= 0 || !falls || fails;
        if (!last) {
            i = next;
            continue;
        }
        if (judge)
            return;
#define EDGE(at, from)                                                                             \
        do {                                                                                       \
            e->to[e->n] = block_of[(uint32_t)(at) - range.begin];                                  \
            e->out[e->n++] = *(from);                                                              \
        } while (0)
        if (target >= 0)
            EDGE(target, &alt); // a branch: the way it takes; a JMP: `alt` is `now` (nothing was written)
        if (falls && fails) {
            EDGE(next, &alt); // the failure word, with what held before
            if (next + 1 < range.end)
                EDGE(next + 1, &now);
        } else if (falls && next < range.end) {
            EDGE(next, &now);
        }
#undef EDGE
        return;
    }
}

// The proofs of one word. Blocks: the first instruction of the word, every place a jump goes
// to, the instruction after a jump, after one that does not go on and after one that can fail
// (its failure word), and the one after that. Rounds: first the worklist with widening until
// nothing changes (a range at a loop head grows to the whole int after two growths), then two
// rounds that take each block's facts again as what its ways in bring, without widening, so
// that a counter the loop's own test bounds gets its bound back; both keep every value above
// the true one. Then the judging pass. No room for the scratch means no proofs, never a refusal.
static void prove_word(pinax_state *st, span range) {
    const uint32_t *code = st->code;
    const uint32_t  n = range.end - range.begin;
    const size_t    mark = st->used;
    uint8_t        *leader = take(st, n, 1);
    uint32_t       *block_of = leader ? take(st, (size_t)n * 4, 4) : NULL;
    if (!block_of) {
        give_back(st, mark);
        return;
    }
    leader[0] = 1;
    for (uint32_t i = range.begin; i < range.end;) {
        const uint32_t   w = code[i], op = w & 0xffu;
        const pnx_opinfo info = opinfo[op];
        const uint32_t   next = i + (info.second ? 2u : 1u);
        int64_t          target = -1;
        bool             falls = true;
        switch (op) {
        case PNX_JMP: target = (int64_t)i + 1 + OP_SAX(w); falls = false; break;
        case PNX_RET: case PNX_RETOK: case PNX_RETF: case PNX_FAIL: case PNX_FAILR: case PNX_FAULT: case PNX_TCALL:
            falls = false; break;
        default:
            if (info.shape == PNX_F_ABC && info.c == PNX_K_J)
                target = (int64_t)i + 1 + (int8_t)(w >> 24);
            else if (info.shape == PNX_F_ABC && info.second == PNX_X_JUMP)
                target = (int64_t)i + 2 + (int32_t)code[i + 1];
            break;
        }
        if (target >= range.begin && target < range.end)
            leader[target - range.begin] = 1;
        if ((target >= 0 || !falls || info.fails) && next < range.end)
            leader[next - range.begin] = 1;
        if (info.fails && next + 1 < range.end)
            leader[next + 1 - range.begin] = 1;
        i = next;
    }
    uint32_t n_blocks = 0;
    for (uint32_t i = range.begin; i < range.end;) {
        if (leader[i - range.begin])
            ++n_blocks;
        block_of[i - range.begin] = n_blocks - 1;
        i += opinfo[code[i] & 0xffu].second ? 2u : 1u;
    }
    uint32_t *start_of = take(st, (size_t)n_blocks * 4, 4);
    facts    *fs = start_of ? take(st, (size_t)n_blocks * sizeof(facts), 8) : NULL;
    uint32_t *queue = fs ? take(st, (size_t)n_blocks * 4, 4) : NULL;
    uint8_t  *queued = queue ? take(st, n_blocks, 1) : NULL;
    uint8_t  *seen = queued ? take(st, n_blocks, 1) : NULL;
    uint32_t *pred_at = seen ? take(st, ((size_t)n_blocks + 1) * 4, 4) : NULL; // the ways into each block
    uint32_t *preds = pred_at ? take(st, (size_t)n_blocks * 2 * 4, 4) : NULL;
    if (!preds) {
        give_back(st, mark);
        return;
    }
    for (uint32_t i = range.begin, b = 0; i < range.end;) {
        if (leader[i - range.begin])
            start_of[b++] = i;
        i += opinfo[code[i] & 0xffu].second ? 2u : 1u;
    }
    edges    e;
    uint32_t n_queue = 0;
    seen[0] = queued[0] = 1;
    queue[n_queue++] = 0;
    while (n_queue) {
        const uint32_t b = queue[--n_queue];
        queued[b] = 0;
        prove_block(st, range, leader, block_of, start_of, fs, b, false, &e);
        for (uint32_t k = 0; k < e.n; ++k) {
            const uint32_t to = e.to[k];
            if (!seen[to]) {
                fs[to] = e.out[k];
                seen[to] = 1;
            } else if (!facts_meet(&fs[to], &e.out[k])) {
                continue;
            }
            if (!queued[to]) {
                queued[to] = 1;
                queue[n_queue++] = to;
            }
        }
    }
    // the narrowing rounds: each block's facts become what its ways in bring now, in order, so
    // that a bound found at a loop's test reaches the head in the same round
    __builtin_memset(pred_at, 0, ((size_t)n_blocks + 1) * 4);
    for (uint32_t b = 0; b < n_blocks; ++b) {
        if (!seen[b])
            continue;
        prove_block(st, range, leader, block_of, start_of, fs, b, false, &e);
        for (uint32_t k = 0; k < e.n; ++k)
            ++pred_at[e.to[k] + 1];
    }
    for (uint32_t b = 0; b < n_blocks; ++b)
        pred_at[b + 1] += pred_at[b];
    for (uint32_t b = 0; b < n_blocks; ++b) {
        if (!seen[b])
            continue;
        prove_block(st, range, leader, block_of, start_of, fs, b, false, &e);
        for (uint32_t k = 0; k < e.n; ++k)
            preds[pred_at[e.to[k]]++] = b;
    }
    for (uint32_t b = n_blocks; b > 0; --b)
        pred_at[b] = pred_at[b - 1];
    pred_at[0] = 0;
    for (unsigned round = 0; round < 4; ++round) {
        bool changed = false;
        for (uint32_t b = 1; b < n_blocks; ++b) { // the first block keeps its empty facts
            if (!seen[b])
                continue;
            facts now;
            bool  first = true;
            for (uint32_t k = pred_at[b]; k < pred_at[b + 1]; ++k) {
                prove_block(st, range, leader, block_of, start_of, fs, preds[k], false, &e);
                for (uint32_t j = 0; j < e.n; ++j) {
                    if (e.to[j] != b)
                        continue;
                    if (first)
                        now = e.out[j];
                    else
                        facts_join(&now, &e.out[j]);
                    first = false;
                }
            }
            if (!first && __builtin_memcmp(&now, &fs[b], sizeof now) != 0) {
                fs[b] = now;
                changed = true;
            }
        }
        if (!changed)
            break;
    }
    for (uint32_t b = 0; b < n_blocks; ++b) {
        if (seen[b])
            prove_block(st, range, leader, block_of, start_of, fs, b, true, &e);
    }
    give_back(st, mark);
}

// For `pnx see --checks`: a line per word (its checks and how many are proven), then a line per
// proven instruction with its source line, the instruction and the reason.
void pnx_checks_report(const pinax_state *st, void (*put)(void *user, const char *text, size_t len), void *user) {
    static const char *const names[256] = {
#define PNX_NAME(name, number, a, b, c, shape, second, fails, roles) [number] = #name,
        PNX_OPS(PNX_NAME)
#undef PNX_NAME
    };
    if (!st->head)
        return;
    uint32_t line_k = 0, line = 0;
    for (uint32_t k = 0; k < st->head->n_words; ++k) {
        const span range = pnx_word_span(st, k);
        uint32_t   checks = 0, proven = 0;
        for (uint32_t i = range.begin; i < range.end; i += opinfo[st->code[i] & 0xffu].second ? 2u : 1u) {
            checks += pnx_checked_op(st->code[i] & 0xffu);
            proven += st->proven[i] != PNX_PROVEN_NONE;
        }
        char    text[256];
        uint8_t digits[24];
        size_t  n = 0;
#define PUT_TEXT(s, len)                                                                           \
        do {                                                                                       \
            for (size_t put_k = 0; put_k < (size_t)(len) && n < sizeof text; ++put_k)              \
                text[n++] = (s)[put_k];                                                            \
        } while (0)
#define PUT_INT(v)                                                                                 \
        do {                                                                                       \
            const uint32_t count = pnx_format_int((int64_t)(v), digits);                           \
            PUT_TEXT(digits, count);                                                               \
        } while (0)
        PUT_TEXT("word ", 5);
        PUT_TEXT(st->words[k].name, __builtin_strlen(st->words[k].name));
        PUT_TEXT(": ", 2);
        PUT_INT(checks);
        PUT_TEXT(checks == 1 ? " check, " : " checks, ", checks == 1 ? 8 : 9);
        PUT_INT(proven);
        PUT_TEXT(" proven\n", 8);
        put(user, text, n);
        for (uint32_t i = range.begin; i < range.end; i += opinfo[st->code[i] & 0xffu].second ? 2u : 1u) {
            for (; line_k < st->head->n_lines; ++line_k) { // the line records rise with the pc
                pnx_linerec rec;
                __builtin_memcpy(&rec, st->lines + (size_t)line_k * sizeof rec, sizeof rec);
                if (rec.pc > i)
                    break;
                line = rec.line;
            }
            if (st->proven[i] == PNX_PROVEN_NONE)
                continue;
            n = 0;
            PUT_TEXT("  line ", 7);
            PUT_INT(line);
            PUT_TEXT(": ", 2);
            PUT_TEXT(names[st->code[i] & 0xffu], __builtin_strlen(names[st->code[i] & 0xffu]));
            PUT_TEXT(": ", 2);
            PUT_TEXT(pnx_proven_text(st->proven[i]), __builtin_strlen(pnx_proven_text(st->proven[i])));
            PUT_TEXT("\n", 1);
            put(user, text, n);
        }
#undef PUT_INT
#undef PUT_TEXT
    }
}

pinax_err pinax_load_bytecode(pinax_state *st, pinax_str bytecode) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !bytecode.ptr)
        return PINAX_ERR_ARGUMENT;
    if (st->head)
        return fail(st, PINAX_ERR_STATE, "a state takes one bytecode container; sources can be added with pinax_load");
    return pnx_load_container(st, bytecode);
}

// the records after the head are read in place: the head keeps them 8-byte aligned
static_assert(sizeof(pnx_head) % 8 == 0 && sizeof(pnx_localrec) % 8 == 0, "container records lose their alignment");

// A shared global the host has not given (or no longer gives, after an image is opened): it
// reads as empty and has no storage. The few bytes a scalar or a buffer reads are zeros here.
static const uint64_t no_storage[2];
static void unshared(pnx_global *g) {
    g->ptr = g->own = (uint8_t *)(uintptr_t)no_storage; // read only: nothing writes a shared global
    g->length = 0;
    if (g->kind == PNX_G_INDEX)
        g->capacity = 1; // one empty slot: every key is not found
}

// The bytes of a container whose head this is: the head, then every record and segment in order.
static uint64_t container_bytes(const pnx_head *h) {
    return sizeof *h + (uint64_t)h->n_words * sizeof(pnx_wordrec) + (uint64_t)h->n_globals * sizeof(pnx_globalrec) +
           (uint64_t)h->n_imports * sizeof(pnx_importrec) + (uint64_t)h->n_iconst * 8 +
           (uint64_t)h->n_sconst * sizeof(pnx_sconst) + (uint64_t)h->n_code * 4 + h->n_strbytes +
           (uint64_t)h->n_lines * sizeof(pnx_linerec) + (uint64_t)h->n_locals * sizeof(pnx_localrec) +
           (uint64_t)h->n_errs * sizeof(pnx_sconst);
}

// The bytes of storage a global record asks for (the loader checks the record first).
static uint64_t storage_bytes(const pnx_globalrec *rec) {
    switch (rec->kind) {
    case PNX_G_INT: return 8;
    case PNX_G_ARRAY:
    case PNX_G_LIST:
    case PNX_G_QUEUE: return (uint64_t)rec->capacity * rec->elem_bytes;
    case PNX_G_BUFFER: return (uint64_t)rec->capacity + 8;
    case PNX_G_TABLE:
    case PNX_G_ROWS: return (uint64_t)rec->capacity * rec->elem_bytes;
    case PNX_G_POOL: return (uint64_t)rec->capacity * ((uint64_t)rec->elem_bytes + 8);
    case PNX_G_INDEX: return (uint64_t)rec->capacity * 4;
    case PNX_G_TASKS: // elem_bytes: the call depth of a task; reserved: the bytes of its region
        return (uint64_t)rec->capacity *
               (sizeof(pnx_task) + (uint64_t)rec->elem_bytes * (PNX_TASK_INTS * 8 + PNX_TASK_STRS * sizeof(pnx_scell) +
                                                                 sizeof(pnx_frame)) +
                ((PNX_TASKS_REGION(rec) + 15u) & ~15u));
    default: return 0;
    }
}

// The word that holds code word `pc`, or UINT32_MAX: after a redefine the words' code is not in
// their order, so this looks at every word (fault paths only).
static uint32_t word_of_pc(const pinax_state *st, uint32_t pc) {
    for (uint32_t k = 0; st->head && k < st->head->n_words; ++k) {
        if (pc >= st->words[k].entry && pc < st->words[k].entry + st->words[k].length)
            return k;
    }
    return UINT32_MAX;
}

static const uint32_t no_word = UINT32_MAX;

pinax_err pnx_load_container(pinax_state *st, pinax_str bytecode) {
    const pnx_program before = pnx_program_now(st);
    pnx_head h;
    if (bytecode.len < sizeof h)
        return fail(st, PINAX_ERR_FORMAT, "bytecode: too short");
    __builtin_memcpy(&h, bytecode.ptr, sizeof h);
    // this version and 8, which differs only in that no GSEL chose a pool or an index (RFC-0065): a container of 5 or 4
    // holds a procedure value as the number of its word, and these as that plus one (RFC-0055)
    if (__builtin_memcmp(h.magic, PNX_MAGIC, 4) != 0 || (h.version != PNX_CONTAINER_VERSION && h.version != 8) ||
        h.order != PNX_ORDER_MARK)
        return fail(st, PINAX_ERR_FORMAT, "bytecode: not a container of this version and byte order");
    const pnx_head base = st->head ? *st->head : (pnx_head){0};
    if (h.base_words != base.n_words || h.base_globals != base.n_globals || h.base_imports != base.n_imports ||
        h.base_iconst != base.n_iconst || h.base_sconst != base.n_sconst || h.base_code != base.n_code ||
        h.base_strbytes != base.n_strbytes || h.base_lines != base.n_lines || h.base_locals != base.n_locals ||
        h.base_errs != base.n_errs)
        return fail(st, PINAX_ERR_FORMAT, "bytecode: the container continues another program than the state holds");
    const uint64_t total = container_bytes(&h);
    if (total != bytecode.len || (uint64_t)base.n_globals + h.n_globals > 0xfffu ||
        (uint64_t)base.n_code + h.n_code > st->region_len || (uint64_t)base.n_words + h.n_words > UINT32_MAX / 2 ||
        (uint64_t)base.n_strbytes + h.n_strbytes > UINT32_MAX / 2 || (uint64_t)base.n_errs + h.n_errs > PNX_MAX_ERRS)
        return fail(st, PINAX_ERR_FORMAT, "bytecode: sizes do not add up or exceed the P0 limits");
    if (h.n_modules > 256 || (base.n_words && h.n_modules) || h.first_module > h.n_sconst ||
        h.n_modules > h.n_sconst - h.first_module || (!h.n_modules && h.first_module))
        return fail(st, PINAX_ERR_FORMAT, "bytecode: the names of the modules do not add up");
    const bool redefines = h.redefine_old != no_word || h.redefine_new != no_word;
    if (redefines && (!st->head || h.redefine_old >= base.n_words || h.redefine_new < base.n_words ||
                      h.redefine_new >= base.n_words + h.n_words))
        return fail(st, PINAX_ERR_FORMAT, "bytecode: the redefined word is not of the program, or the new one not of the container");
    // the words of the container are read in place, so whether it renames is known from its record
    const bool renames = redefines && bytecode.ptr[sizeof h + (size_t)(h.redefine_new - base.n_words) * sizeof(pnx_wordrec) +
                                                   __builtin_offsetof(pnx_wordrec, reserved)] == PNX_WORD_TAKES_NAME;
    const bool trades = redefines && !renames;

    const size_t mark = st->used;
    pinax_err err = PINAX_ERR_NO_ROOM;
    const char *why = "block too small for the code and its globals";
    const uint32_t adds[PNX_PARTS] = {h.n_words,   h.n_globals, h.n_imports, h.n_iconst, h.n_sconst, h.n_code, h.n_strbytes,
                                      h.n_lines,   h.n_locals,  h.n_errs,    h.n_words,  h.n_code,    h.n_imports,
                                      h.n_globals};
    for (unsigned part = 0; part < PNX_PARTS; ++part) {
        if (!part_room(st, part, adds[part]))
            goto rollback;
    }
    // the records go in after what is there; the counts become the totals once they are in
    const uint8_t *p = bytecode.ptr + sizeof h;
#define APPEND(part, count)                                                                                 \
    do {                                                                                                    \
        const size_t bytes_ = (size_t)(count) * part_item[part];                                            \
        if (bytes_)                                                                                         \
            __builtin_memcpy((uint8_t *)part_get(st, part) + (size_t)part_count(st, part) * part_item[part], \
                             p, bytes_);                                                                    \
        p += bytes_;                                                                                        \
    } while (0)
    APPEND(PNX_PART_WORDS, h.n_words);
    APPEND(PNX_PART_GLOBALRECS, h.n_globals);
    APPEND(PNX_PART_IMPORTRECS, h.n_imports);
    APPEND(PNX_PART_ICONST, h.n_iconst);
    APPEND(PNX_PART_SCONST, h.n_sconst);
    APPEND(PNX_PART_CODE, h.n_code);
    APPEND(PNX_PART_STRBYTES, h.n_strbytes);
    APPEND(PNX_PART_LINES, h.n_lines);
    APPEND(PNX_PART_LOCALS, h.n_locals);
    APPEND(PNX_PART_ERRS, h.n_errs);
#undef APPEND
    st->counts = (pnx_head){.magic = {'P', 'N', 'X', 'B'},
                            .version = PNX_CONTAINER_VERSION,
                            .order = PNX_ORDER_MARK,
                            .n_words = base.n_words + h.n_words,
                            .n_globals = base.n_globals + h.n_globals,
                            .n_imports = base.n_imports + h.n_imports,
                            .n_iconst = base.n_iconst + h.n_iconst,
                            .n_sconst = base.n_sconst + h.n_sconst,
                            .n_code = base.n_code + h.n_code,
                            .n_strbytes = base.n_strbytes + h.n_strbytes,
                            .n_lines = base.n_lines + h.n_lines,
                            .n_locals = base.n_locals + h.n_locals,
                            .n_errs = base.n_errs + h.n_errs,
                            .redefine_old = no_word,
                            .redefine_new = no_word,
                            .n_modules = base.n_modules + h.n_modules, // one of the two is 0, checked above
                            .first_module = base.n_modules ? base.first_module : h.first_module};
    st->head = &st->counts;
    const pnx_head *const now = st->head;
    pnx_wordrec *const words = (pnx_wordrec *)(uintptr_t)st->words;

    err = PINAX_ERR_FORMAT;
    why = "bytecode: bad word record";
    for (uint32_t k = base.n_words; k < now->n_words; ++k) {
        const pnx_wordrec *word = &words[k];
        if (word->counted)
            st->word_counts[k] = (pnx_counts){word->int_args, word->str_args, word->int_results, word->str_results,
                                              word->fails != 0, false};
        const uint32_t expected = k == base.n_words ? base.n_code : words[k - 1].entry + words[k - 1].length;
        if (!terminated(word->name, sizeof word->name) || !terminated(word->signature, sizeof word->signature) ||
            (!word->counted && !pnx_signature_counts(word->signature, &st->word_counts[k])) ||
            st->word_counts[k].str_args > PNX_MAX_STR_ARGS || st->word_counts[k].str_results > PNX_MAX_STR_RESULTS ||
            word->entry != expected || word->length == 0 || word->length > now->n_code - word->entry ||
            word->int_cells > 256 || word->str_cells > 256 || word->reserved2 != 0 ||
            (word->reserved != 0 && (word->reserved != PNX_WORD_TAKES_NAME || k != h.redefine_new)))
            goto rollback;
    }
    if ((h.n_words == 0 && h.n_code != 0) ||
        (h.n_words && words[now->n_words - 1].entry + words[now->n_words - 1].length != now->n_code)) {
        why = "bytecode: code without words, or words that do not cover the code";
        goto rollback;
    }
    why = "bytecode: bad line record";
    for (uint32_t k = base.n_lines, before_pc = 0; k < now->n_lines; ++k) {
        pnx_linerec rec;
        __builtin_memcpy(&rec, st->lines + (size_t)k * sizeof rec, sizeof rec);
        if (rec.pc < base.n_code || rec.pc >= now->n_code || (k > base.n_lines && rec.pc <= before_pc))
            goto rollback;
        before_pc = rec.pc;
    }
    why = "bytecode: bad string constant";
    for (uint32_t k = base.n_sconst; k < now->n_sconst; ++k)
        if ((uint64_t)st->sconst[k].offset + st->sconst[k].length > now->n_strbytes)
            goto rollback;

    for (uint32_t k = base.n_imports; k < now->n_imports; ++k) {
        const pnx_importrec *rec = &st->importrecs[k];
        err = PINAX_ERR_FORMAT;
        why = "bytecode: bad import record";
        if (!terminated(rec->module, sizeof rec->module) || !terminated(rec->name, sizeof rec->name) ||
            !terminated(rec->signature, sizeof rec->signature))
            goto rollback;
        const pnx_host *found = NULL;
        bool named = false;
        for (uint32_t j = 0; j < st->n_hosts && !found; ++j) {
            if (text_equal(st->hosts[j].module, rec->module) && text_equal(st->hosts[j].name, rec->name)) {
                named = true;
                if (text_equal(st->hosts[j].signature, rec->signature))
                    found = &st->hosts[j];
            }
        }
        if (!found && !named && rec->module[0] == '@') { // a C function named by extern
            uint32_t index;
            err = pnx_extern_link(st, rec->module, rec->name, rec->signature, &index);
            why = st->error_text;
            if (err != PINAX_OK)
                goto rollback;
            found = &st->hosts[index];
        }
        if (!found) {
            err = named ? PINAX_ERR_SIGNATURE : PINAX_ERR_NOT_FOUND;
            why = named ? "a host word has another signature than the code expects"
                        : "the code uses a host word that is not registered";
            goto rollback;
        }
        st->imports[k] = found;
    }

    uint8_t *first_global = (uint8_t *)(uintptr_t)(before.seg_global != empty_bytes ? before.seg_global : NULL);
    for (uint32_t k = base.n_globals; k < now->n_globals; ++k) {
        const pnx_globalrec *rec = &st->globalrecs[k];
        pnx_global *g = &st->globals[k];
        uint64_t bytes;
        err = PINAX_ERR_FORMAT;
        why = "bytecode: bad global record";
        if (!terminated(rec->name, sizeof rec->name) || !terminated(rec->type, sizeof rec->type) || rec->capacity == 0)
            goto rollback;
        switch (rec->kind) {
        case PNX_G_ARRAY:
        case PNX_G_LIST:
        case PNX_G_QUEUE: { // cells of a width (RFC-0025): the bytes and the code must agree
            const uint32_t width = PNX_GREC_WIDTH(rec);
            const bool work = rec->kind == PNX_G_ARRAY && (rec->reserved & 0xffu) == PNX_GLOBAL_WORK && rec->elem_bytes == 8;
            if (width > PNX_W_COUNT || rec->elem_bytes != (width ? width_bytes[width - 1] : 8u) ||
                ((rec->reserved & 0xffu) > 4 && !work) || rec->reserved >> 16)
                goto rollback;
            break;
        }
        case PNX_G_INT:
        case PNX_G_BUFFER: break;
        case PNX_G_TABLE:
        case PNX_G_ROWS:
        case PNX_G_POOL:
            if (rec->elem_bytes == 0)
                goto rollback;
            break;
        case PNX_G_INDEX: { // slots: a power of two; the key field must lie inside an earlier table
            const uint32_t table = rec->elem_bytes & 0xfffu, offset = (rec->elem_bytes >> 12) & 0xfffu,
                           extra = rec->elem_bytes >> 24;
            const uint32_t is_str = rec->reserved & 1u;
            if ((rec->capacity & (rec->capacity - 1)) != 0 || table >= k || (rec->reserved & ~5u) ||
                (st->globals[table].kind != PNX_G_TABLE && st->globals[table].kind != PNX_G_ROWS &&
                 st->globals[table].kind != PNX_G_POOL) || // a pool since RFC-0038, never shared
                (st->globals[table].kind == PNX_G_POOL && (rec->reserved & 4u)) ||
                (!is_str && extra >= PNX_W_COUNT) ||
                offset + (is_str ? 1u + extra : width_bytes[extra]) > st->globals[table].elem_bytes)
                goto rollback;
            break;
        }
        case PNX_G_TASKS: // elem_bytes: the call depth of a task; reserved: the bytes of its region
            if (rec->capacity > 4096 || rec->elem_bytes == 0 || rec->elem_bytes > 4096 || PNX_TASKS_REGION(rec) > (1u << 24))
                goto rollback;
            if (rec->reserved & PNX_TASKS_TURNS) { // the turn limit, after "tasks" (RFC-0029 P-L3)
                uint64_t turns;
                __builtin_memcpy(&turns, rec->type + 16, sizeof turns);
                if (turns == 0 || turns > INT64_MAX)
                    goto rollback;
            }
            break;
        default: goto rollback;
        }
        bytes = storage_bytes(rec);
        const bool shared = rec->kind == PNX_G_INDEX ? (rec->reserved & 4u) != 0
                          : rec->kind != PNX_G_TASKS && (rec->reserved & 0xffu) == 4;
        if (shared && (rec->kind == PNX_G_QUEUE || rec->kind == PNX_G_POOL))
            goto rollback;
        err = PINAX_ERR_NO_ROOM;
        why = "block too small for the code and its globals";
        if (bytes > SIZE_MAX / 2)
            goto rollback;
        g->ptr = g->own = shared ? NULL : take(st, (size_t)bytes, 8); // shared: no storage of its own
        if (!g->ptr && !shared)
            goto rollback;
        g->kind = rec->kind;
        g->elem_bytes = rec->kind == PNX_G_TABLE || rec->kind == PNX_G_ROWS || rec->kind == PNX_G_POOL ||
                                rec->kind == PNX_G_ARRAY || rec->kind == PNX_G_LIST || rec->kind == PNX_G_QUEUE
                            ? rec->elem_bytes
                            : 8;
        g->width = (uint8_t)(PNX_GREC_WIDTH(rec) ? PNX_GREC_WIDTH(rec) - 1 : PNX_W_64);
        g->work = rec->kind == PNX_G_ARRAY && (rec->reserved & 0xffu) == PNX_GLOBAL_WORK;
        g->capacity = rec->kind == PNX_G_INT ? 1 : rec->capacity;
        g->length = rec->kind == PNX_G_LIST || rec->kind == PNX_G_ROWS || rec->kind == PNX_G_QUEUE ? 0 : g->capacity;
        st->qturn += rec->kind == PNX_G_QUEUE; // a new queue: a task waiting for a queue looks again
        if (rec->kind == PNX_G_POOL) { // every slot is free: slot k links to k + 1
            uint8_t *meta = g->ptr + (size_t)g->capacity * g->elem_bytes;
            for (uint32_t slot = 0; slot < g->capacity; ++slot) {
                const uint32_t next = slot + 1 < g->capacity ? slot + 2 : 0;
                __builtin_memcpy(meta + (size_t)slot * 8 + 4, &next, 4);
            }
            g->head = 1;
        }
        if (rec->kind == PNX_G_TASKS) { // every task gets its registers, its control stack and its region
            pnx_task *tasks = (pnx_task *)(void *)g->ptr;
            uint8_t  *room = (uint8_t *)(tasks + g->capacity);
            const uint32_t depth = rec->elem_bytes, region = (PNX_TASKS_REGION(rec) + 15u) & ~15u;
            if ((uint64_t)(room - st->region) + bytes > UINT32_MAX) {
                why = "block too large for tasks: their regions must lie within 4 GiB of the main one";
                goto rollback;
            }
            for (uint32_t slot = 0; slot < g->capacity; ++slot) {
                pnx_task *t = &tasks[slot];
                t->int_slots = depth * PNX_TASK_INTS;
                t->str_slots = depth * PNX_TASK_STRS;
                t->depth_max = depth;
                t->ibank = (int64_t *)(void *)room;
                room += (size_t)t->int_slots * 8;
                t->sbank = (pnx_scell *)(void *)room;
                room += (size_t)t->str_slots * sizeof(pnx_scell);
                t->ctrl = (pnx_frame *)(void *)room;
                room += (size_t)depth * sizeof(pnx_frame);
                t->region_base = (uint32_t)(room - st->region);
                t->region_bytes = PNX_TASKS_REGION(rec);
                t->apart = (rec->reserved & PNX_TASKS_APART) != 0;
                t->turns = 0;
                if (rec->reserved & PNX_TASKS_TURNS)
                    __builtin_memcpy(&t->turns, rec->type + 16, sizeof t->turns);
                st->turn_limits = st->turn_limits || t->turns;
                room += region;
            }
            g->head = g->capacity - 1; // run_all takes the slot after the one it took last: slot 0 first
        }
        if (rec->kind == PNX_G_INDEX) {
            if (st->globals[rec->elem_bytes & 0xfffu].kind == PNX_G_POOL)
                st->globals[rec->elem_bytes & 0xfffu].key = 1; // free looks for the indexes over it
            g->key = rec->elem_bytes;
            g->key_is_str = (rec->reserved & 1u) != 0;
            g->elem_bytes = 4;
        }
        g->shared = shared;
        if (shared)
            unshared(g);
        if (!first_global && !shared)
            first_global = g->ptr;
    }
    st->segment[PNX_SEG_GLOBAL] = first_global ? first_global : empty_bytes;

    // redefine with another signature: the new word takes the name, the old one keeps its code
    // under a name no source writes (RFC-0040 part D)
    if (renames) {
        pnx_wordrec *old = &words[h.redefine_old];
        const pnx_wordrec *made = &words[h.redefine_new];
        err = PINAX_ERR_FORMAT;
        why = "bytecode: the word that takes the name has another name or module";
        if (!text_equal(old->name, made->name) || old->module != made->module || old->name[0] == '(')
            goto rollback;
        st->undo_word = *old; // put back by pnx_program_restore until the load is final
        st->undo_old = h.redefine_old, st->undo_new = no_word;
        st->undo_pending = true;
        old->name[0] = '(';
        __builtin_memcpy(old->name + 1, made->name, sizeof old->name - 2);
        old->name[sizeof old->name - 1] = '\0';
    }
    // redefine: the old word's number runs the new body, and the new word keeps the old code
    if (trades) {
        pnx_wordrec *old = &words[h.redefine_old], *made = &words[h.redefine_new];
        err = PINAX_ERR_FORMAT;
        why = "bytecode: the redefined word has another signature";
        pnx_counts old_counts = st->word_counts[h.redefine_old], made_counts = st->word_counts[h.redefine_new];
        old_counts.yields = made_counts.yields = false; // the mark is worked out below, not part of the signature
        if (!text_equal(old->signature, made->signature) ||
            __builtin_memcmp(&old_counts, &made_counts, sizeof(pnx_counts)) != 0)
            goto rollback;
        st->undo_word = *old; // put back by pnx_program_restore until the load is final
        st->undo_old = h.redefine_old, st->undo_new = h.redefine_new;
        st->undo_pending = true;
        const uint32_t entry = old->entry, length = old->length;
        const uint16_t ic = old->int_cells, sc = old->str_cells;
        old->entry = made->entry, old->length = made->length, old->int_cells = made->int_cells, old->str_cells = made->str_cells;
        made->entry = entry, made->length = length, made->int_cells = ic, made->str_cells = sc;
    }
    err = PINAX_ERR_FORMAT;
    why = "bytecode: bad name of a failure code";
    for (uint32_t k = base.n_errs; k < now->n_errs; ++k) {
        const pnx_sconst rec = st->errs[k];
        if (rec.length == 0 || rec.length > 31 || rec.offset > now->n_strbytes || rec.length > now->n_strbytes - rec.offset)
            goto rollback;
    }
    why = "bytecode: bad name of a module";
    for (uint32_t k = 0; k < h.n_modules; ++k) { // written as a module's name is, or empty
        pnx_sconst rec;
        __builtin_memcpy(&rec, &st->sconst[h.first_module + k], sizeof rec);
        if (rec.length > 31 || rec.offset > now->n_strbytes || rec.length > now->n_strbytes - rec.offset)
            goto rollback;
        const uint8_t *text = st->segment[PNX_SEG_CONST] + rec.offset;
        for (uint32_t j = 0; j < rec.length; ++j) {
            const uint8_t ch = text[j];
            if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || (j && ch >= '0' && ch <= '9')))
                goto rollback;
        }
    }
    why = "bytecode: bad local record";
    for (uint32_t k = base.n_locals; k < now->n_locals; ++k) {
        pnx_localrec rec;
        __builtin_memcpy(&rec, st->localrecs + (size_t)k * sizeof rec, sizeof rec);
        if (rec.word >= now->n_words)
            goto rollback;
        const pnx_wordrec *word = &words[rec.word];
        if (rec.from >= rec.to || rec.to > word->length || rec.bank > 1 || rec.reg >= (rec.bank ? word->str_cells : word->int_cells) ||
            rec.kind > PINAX_VALUE_ERR || (rec.bank == 1) != (rec.kind == PINAX_VALUE_STR) || !rec.name[0] ||
            !terminated(rec.name, sizeof rec.name) || !terminated(rec.type, sizeof rec.type))
            goto rollback;
    }

    // the three checks over the words that came, and over the redefined word, which has new code
    __builtin_memset(st->region, 0, now->n_code); // scratch: which code words start an instruction
    for (uint32_t k = base.n_words, pass = 0; pass < 2; ++k) {
        if (k >= now->n_words) {
            if (++pass == 2 || !trades)
                break;
            k = h.redefine_old; // the second pass: that one word
            pass = 1;
        }
        if (trades && k == h.redefine_new && pass == 0)
            continue; // it holds the old word's code, checked when that word came
        const span range = pnx_word_span(st, k);
        why = check_word(st, k, range, st->region);
        if (why)
            goto rollback;
        // room for the second check: one set of registers for every code word of this word
        const size_t flow_mark = st->used;
        regset *sets = take(st, (size_t)(range.end - range.begin) * (sizeof(regset) + 4 + 1), 8);
        if (!sets) {
            err = PINAX_ERR_NO_ROOM;
            why = "block too small to check the code";
            goto rollback;
        }
        why = check_flow(st, k, range, sets);
        give_back(st, flow_mark);
        if (why)
            goto rollback;
        const size_t needed = st->needed; // RFC-0023: which checks cannot fire; never refuses, so a scratch
        prove_word(st, range);            // that did not fit is not a size the host is told
        st->needed = needed;
        if (pass == 1)
            break;
    }
    if (trades) // the old word's number runs new code: its mark and its callers' may change either way
        mark_yields_all(st);
    else
        mark_yields_from(st, base.n_words);
    if (trades) { // the old word's locals now describe the code the new word holds; done last, as it is in place
        for (uint32_t k = 0; k < base.n_locals; ++k) {
            pnx_localrec rec;
            uint8_t     *at = (uint8_t *)(uintptr_t)st->localrecs + (size_t)k * sizeof rec;
            __builtin_memcpy(&rec, at, sizeof rec);
            if (rec.word == h.redefine_old) {
                rec.word = h.redefine_new;
                __builtin_memcpy(at, &rec, sizeof rec);
            }
        }
    }
    st->region_used = 0;
    return PINAX_OK;

rollback:
    (void)mark;
    pnx_program_restore(st, &before); // puts a traded word back too
    return fail(st, err, why);
}

// The program as one container for an empty state (base zero). Gives its length; written only when it fits.
static uint64_t program_container(const pinax_state *st, unsigned char *out, size_t cap) {
    pnx_head h = *st->head;
    h.base_words = h.base_globals = h.base_imports = h.base_iconst = h.base_sconst = h.base_code = h.base_strbytes =
        h.base_lines = h.base_locals = h.base_errs = 0;
    h.redefine_old = h.redefine_new = no_word;
    // the modules' names lie in the declaration tables: they go in as string constants after the program's own. A
    // program that came from a container has them there already.
    const uint32_t n_names = st->symbols.kept ? st->symbols.n[PNX_SYM_SRCMODS] : 0;
    uint32_t name_bytes = 0;
    for (uint32_t k = 0; k < n_names; ++k)
        name_bytes += (uint32_t)pnx_module_name(st, k).len;
    if (n_names) {
        h.n_modules = n_names;
        h.first_module = h.n_sconst;
        h.n_sconst += n_names;
        h.n_strbytes += name_bytes;
    }
    const uint64_t total = container_bytes(&h);
    if (total > cap)
        return total;
    unsigned char *p = out;
    __builtin_memcpy(p, &h, sizeof h);
    p += sizeof h;
    for (unsigned part = 0; part <= PNX_PART_ERRS; ++part) {
        const size_t bytes = (size_t)part_count(st, part) * part_item[part];
        if (bytes)
            __builtin_memcpy(p, part_get(st, part), bytes);
        if (part == PNX_PART_WORDS) { // a name once taken from an older word is the word's own here
            for (uint32_t k = 0; k < st->head->n_words; ++k)
                p[(size_t)k * sizeof(pnx_wordrec) + __builtin_offsetof(pnx_wordrec, reserved)] = 0;
        }
        p += bytes;
        if (part == PNX_PART_SCONST) {
            uint32_t at = st->head->n_strbytes;
            for (uint32_t k = 0; k < n_names; ++k, p += sizeof(pnx_sconst)) {
                const pnx_sconst rec = {at, (uint32_t)pnx_module_name(st, k).len};
                __builtin_memcpy(p, &rec, sizeof rec);
                at += rec.length;
            }
        } else if (part == PNX_PART_STRBYTES) {
            for (uint32_t k = 0; k < n_names; ++k) {
                const pinax_str text = pnx_module_name(st, k);
                if (text.len)
                    __builtin_memcpy(p, text.ptr, text.len);
                p += text.len;
            }
        }
    }
    return total;
}

size_t pnx_program_bytes(const pinax_state *st, unsigned char *out, size_t cap) {
    if (!st->head)
        return 0;
    const uint64_t total = program_container(st, out, cap);
    return total > cap ? 0 : (size_t)total;
}

pinax_err pinax_bytecode_save(pinax_state *st, pinax_mem out, size_t *written) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !written || (!out.ptr && out.len))
        return PINAX_ERR_ARGUMENT;
    *written = 0;
    if (!st->head)
        return fail(st, PINAX_ERR_STATE, "no code loaded");
    if (st->host_cur || st->nest || st->loading)
        return fail(st, PINAX_ERR_STATE, "a load is not finished or a host procedure is running");
    for (uint32_t k = 0; k < st->head->n_words; ++k) {
        if (text_equal(st->words[k].name, PNX_LOAD_WORD))
            return fail(st, PINAX_ERR_STATE,
                        "a source has code outside definitions, which loading bytecode does not run; write it as a procedure");
        // the loader takes the code in the order of the words: a body traded by redefine is out of it
        if (st->words[k].entry != (k ? st->words[k - 1].entry + st->words[k - 1].length : 0))
            return fail(st, PINAX_ERR_STATE, "a procedure was redefined in this state; load the sources anew and save that");
    }
    const uint64_t total = program_container(st, out.ptr, out.len);
    if (total > SIZE_MAX)
        return fail(st, PINAX_ERR_NO_ROOM, "the program is larger than memory");
    *written = (size_t)total;
    return total > out.len ? fail(st, PINAX_ERR_NO_ROOM, "the room given is too small for the bytecode") : PINAX_OK;
}

// ---- finding and running -----------------------------------------------------------------

// A task holds places in the code (where it goes on, where its calls return): while one lives,
// the code must not move under it.
// ---- compaction ------------------------------------------------------------------------

// A load that declares takes a fresh copy of the whole program (its container, the loader's
// tables, the symbol tables), and the copy it replaces is left in the block, between the storage
// of the globals declared earlier, which stays where it is (RFC-0024). After such a load the live
// pieces are moved down over the dead ones, in address order, so that the block holds one copy.
// Only when nothing points into the block from a run: no run suspended, no load half done, no
// host word running, no task alive (a task's saved context points into its slot).

typedef struct piece {
    uint8_t  *at;
    size_t    bytes;
    ptrdiff_t by;
} piece;

// Where an address lies after the move: in the piece that holds it, moved with it; or the same
// (an address outside every piece: the host's memory, the fixed front of the block, NULL).
static void *moved_to(const piece *pieces, uint32_t n, const void *p) {
    const uintptr_t a = (uintptr_t)p;
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        const uintptr_t from = (uintptr_t)pieces[mid].at;
        if (a < from)
            hi = mid;
        else if (a >= from + pieces[mid].bytes)
            lo = mid + 1;
        else
            return (uint8_t *)p + pieces[mid].by;
    }
    return (void *)p;
}
#define RELOC(field) ((field) = (typeof(field))moved_to(pieces, n, (const void *)(field)))

typedef struct compacted {
    const piece *pieces;
    uint32_t     n;
} compacted;

static void *compacted_to(void *user, const void *p) {
    const compacted *c = user;
    return moved_to(c->pieces, c->n, p);
}

void pnx_load_done(pinax_state *st) {
    st->undo_pending = false;
    pnx_compact(st);
}

void pnx_compact(pinax_state *st) {
    if (!st->head || st->suspended || st->loading || st->host_cur || st->nest || st->frozen || pnx_tasks_alive(st))
        return;
    const pnx_head *h = st->head;
    pnx_symbols    *sy = &st->symbols;
    const uint32_t  most = h->n_globals + PNX_PARTS + PNX_SYMS + sy->n_chunks + 2;
    const size_t    mark = st->used;
    piece *pieces = take(st, (size_t)most * sizeof(piece), 8); // the list of live pieces, as scratch above them all
    if (!pieces) {
        give_back(st, mark);
        return;
    }
    uint32_t n = 0;
    for (unsigned part = 0; part < PNX_PARTS; ++part) { // each part at its capacity: the room to grow stays
        if (st->part_cap[part])
            pieces[n++] = (piece){part_get(st, part), (size_t)st->part_cap[part] * part_item[part], 0};
    }
    const pnx_globalrec *recs = st->globalrecs;
    // the fixed front: the last of it is the handles, or the host's stores, taken after them and before any code
    const uint8_t *const floor = st->n_stores ? st->stores[st->n_stores - 1].ptr + st->stores[st->n_stores - 1].bytes
                                              : (const uint8_t *)st->handles + sizeof(pnx_handle_slot) * st->handle_slots;
    for (uint32_t k = 0; k < h->n_globals; ++k) {
        const pnx_global *g = &st->globals[k];
        if (!g->shared && g->own >= floor && g->own < st->block + mark)
            pieces[n++] = (piece){g->own, (size_t)storage_bytes(&recs[k]), 0};
    }
    for (unsigned t = 0; sy->kept && t < PNX_SYMS; ++t) { // the compiler's tables, at their capacity
        if (sy->ptr[t] && sy->cap[t])
            pieces[n++] = (piece){sy->ptr[t], pnx_symbols_bytes(st, t), 0};
    }
    for (uint32_t k = 0; sy->kept && k < sy->n_chunks; ++k)
        pieces[n++] = (piece){sy->chunk[k], sy->chunk_cap[k], 0};
    for (uint32_t i = 1; i < n; ++i) { // by address; nearly in order already
        const piece p = pieces[i];
        uint32_t    j = i;
        while (j > 0 && pieces[j - 1].at > p.at)
            pieces[j] = pieces[j - 1], --j;
        pieces[j] = p;
    }
    uint8_t *cursor = (uint8_t *)(uintptr_t)(((uintptr_t)floor + 15u) & ~(uintptr_t)15u);
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t *const dst = (uint8_t *)(uintptr_t)(((uintptr_t)cursor + 15u) & ~(uintptr_t)15u);
        if (dst > pieces[i].at || pieces[i].at + pieces[i].bytes > st->block + mark) { // not the layout this expects: leave the block as it is
            give_back(st, mark);
            return;
        }
        if (dst != pieces[i].at)
            __builtin_memmove(dst, pieces[i].at, pieces[i].bytes);
        pieces[i].by = dst - pieces[i].at;
        cursor = dst + pieces[i].bytes;
    }
    for (unsigned part = 0; part < PNX_PARTS; ++part)
        part_set(st, part, moved_to(pieces, n, part_get(st, part)));
    RELOC(st->segment[PNX_SEG_GLOBAL]);
    if (sy->kept) {
        compacted moves = {pieces, n};
        pnx_symbols_relocate(st, compacted_to, &moves);
    }
    for (uint32_t k = 0; k < h->n_globals; ++k) {
        pnx_global *g = &st->globals[k];
        if (g->shared)
            continue;
        const uint8_t *const was = g->own;
        RELOC(g->own);
        RELOC(g->ptr); // the host's memory, when bound, lies in no piece and stays
        const ptrdiff_t by = g->own - was;
        for (uint32_t slot = 0; g->kind == PNX_G_TASKS && slot < g->capacity; ++slot) {
            pnx_task *t = (pnx_task *)(void *)g->own + slot;
            RELOC(t->ibank), RELOC(t->sbank), RELOC(t->ctrl), RELOC(t->parent);
            RELOC(t->ctx.ibank), RELOC(t->ctx.sbank), RELOC(t->ctx.ctrl);
            t->region_base = (uint32_t)((ptrdiff_t)t->region_base + by); // offsets from the region, which stays
            t->ctx.region_used = (uint32_t)((ptrdiff_t)t->ctx.region_used + by);
            t->ctx.region_len = (uint32_t)((ptrdiff_t)t->ctx.region_len + by);
            t->ctx.region_floor = (uint32_t)((ptrdiff_t)t->ctx.region_floor + by);
            t->ptn = (pnx_ptn_found){0};
        }
    }
    st->calls.n = st->fail_n = 0; // code places
    st->fault_ibank = NULL, st->fault_sbank = NULL; // read right after the fault, as an image does not carry them
    st->ptn = (pnx_ptn_found){0};                   // a match's offsets into a global's storage do not survive the move
    give_back(st, mark);
    st->used = (size_t)(cursor - st->block);
}
#undef RELOC

// ---- effects (RFC-0040 part G) --------------------------------------------------------------

// The global instruction i names, NONE when none; PNX_GSELECTED when a GSEL chose it.
static uint32_t effect_global(const pinax_state *st, uint32_t i) {
    const uint32_t   w = st->code[i];
    const pnx_opinfo info = opinfo[w & 0xffu];
    const uint32_t   x = info.second ? st->code[i + 1] : 0;
    uint32_t         g = UINT32_MAX;
    if (info.shape == PNX_F_GLOBAL)
        g = OP_BX(w);
    else if (info.a == PNX_K_G)
        g = OP_A(w);
    else if (info.b == PNX_K_G)
        g = OP_B(w);
    else if (info.c == PNX_K_G)
        g = OP_C(w);
    if (info.second == PNX_X_GLOBAL)
        g = (w & 0xffu) == PNX_LMOD ? x & 0xffffu : x;
    else if (info.second == PNX_X_FIELD)
        g = (x & 0xfffu) == PNX_FSELECTED ? PNX_GSELECTED : x & 0xfffu;
    return g;
}

static void effect_note(uint16_t *list, uint32_t *n, uint32_t g) {
    for (uint32_t k = 0; k < *n; ++k) {
        if (list[k] == g)
            return;
    }
    if (*n < 32)
        list[(*n)++] = (uint16_t)g;
}

pinax_err pnx_word_effects(pinax_state *st, uint32_t word, pnx_effects *out) {
    *out = (pnx_effects){.pub = {.struct_size = sizeof(pinax_effects)}};
    if (!st->head || word >= st->head->n_words)
        return fail(st, PINAX_ERR_NOT_FOUND, "no such word");
    const uint32_t n = st->head->n_words;
    const size_t   mark = st->used; // the block as scratch, given back below (as mark_yields_all does)
    uint8_t       *seen = take(st, (n + 7u) / 8u, 1);
    uint32_t      *work = take(st, (size_t)n * 4, 4);
    if (!seen || !work) {
        give_back(st, mark);
        return fail(st, PINAX_ERR_NO_ROOM, "block too small to walk the calls");
    }
    uint32_t n_work = 0;
#define EFFECT_PUSH(k)                                                                             \
    do {                                                                                           \
        const uint32_t push_k = (k);                                                               \
        if (push_k < n && !(seen[push_k / 8] >> (push_k % 8) & 1u)) {                              \
            seen[push_k / 8] |= (uint8_t)(1u << (push_k % 8));                                     \
            work[n_work++] = push_k;                                                               \
        }                                                                                          \
    } while (0)
    EFFECT_PUSH(word);
    uint32_t effects = 0;
    while (n_work) {
        const uint32_t k = work[--n_work];
        const span     range = pnx_word_span(st, k);
        for (uint32_t i = range.begin; i < range.end; i += opinfo[st->code[i] & 0xffu].second ? 2u : 1u) {
            const uint32_t   op = st->code[i] & 0xffu;
            const pnx_opinfo info = opinfo[op];
            const uint32_t   x = info.second ? st->code[i + 1] : 0;
            if (op == PNX_CALL || op == PNX_TCALL) {
                EFFECT_PUSH(x);
                continue;
            }
            if (op == PNX_CALLR || op == PNX_TSPAWN || op == PNX_TSPAWNW) { // a word value: any of its signature
                const uint32_t want = op == PNX_CALLR ? x : 0;
                for (uint32_t v = 0; v < n; ++v) {
                    const pnx_counts c = st->word_counts[v];
                    const uint32_t   has = (uint32_t)c.int_args | (uint32_t)c.str_args << 8 | (uint32_t)c.int_results << 16 |
                                         (uint32_t)c.str_results << 24 | (st->words[v].fails ? 1u << 31 : 0u);
                    if (has == want && !text_equal(st->words[v].name, "(load)"))
                        EFFECT_PUSH(v);
                }
            }
            if (op == PNX_HCALL || op == PNX_HCALLF) {
                const pnx_host *h = st->imports[x];
                if (h->module[0] == '@') { // a C function of extern
                    effects |= PINAX_EFFECT_ANYTHING;
                    continue;
                }
                if (h->flags & PINAX_WORD_PURE)
                    continue;
                uint32_t touch = (h->flags & PINAX_WORD_READS ? PINAX_EFFECT_READS_OUTSIDE : 0u) |
                                 (h->flags & PINAX_WORD_WRITES ? PINAX_EFFECT_WRITES_OUTSIDE : 0u);
                if (!touch)
                    touch = PINAX_EFFECT_READS_OUTSIDE | PINAX_EFFECT_WRITES_OUTSIDE;
                effects |= touch;
                pinax_effects *p = &out->pub;
                uint32_t       m = 0;
                while (m < p->n_modules && m < 16 && !text_equal(p->module[m], h->module))
                    ++m;
                if (m == p->n_modules) {
                    if (m < 16)
                        p->module[m] = h->module;
                    ++p->n_modules;
                }
                if (m < 16)
                    p->module_effects[m] |= touch;
                continue;
            }
            const uint32_t g = effect_global(st, i);
            if (g == UINT32_MAX || op == PNX_GSEL)
                continue;
            const bool writes = pnx_writes_global(op) || op == PNX_TSPAWN || op == PNX_TSPAWNW || op == PNX_TRUNALL ||
                                (g < st->head->n_globals && st->globals[g].kind == PNX_G_TASKS) ||
                                (op == PNX_LMOD && (OP_C(st->code[i]) & PNX_LM_OP) != PNX_LM_FIND);
            if (op == PNX_LMOD && (OP_C(st->code[i]) & PNX_LM_OP) == PNX_LM_COPY) { // and it reads where it copies from
                effects |= PINAX_EFFECT_READS_GLOBALS;
                if (st->code[i + 1] >> 16)
                    effect_note(out->reads, &out->n_reads, (st->code[i + 1] >> 16) - 1);
                else
                    out->chosen_read = true;
            }
            effects |= writes ? PINAX_EFFECT_WRITES_GLOBALS : PINAX_EFFECT_READS_GLOBALS;
            if (g == PNX_GSELECTED || g == PNX_FSELECTED || g >= st->head->n_globals) {
                if (writes)
                    out->chosen_write = true;
                else
                    out->chosen_read = true;
            } else if (writes) {
                effect_note(out->writes, &out->n_writes, g);
            } else {
                effect_note(out->reads, &out->n_reads, g);
            }
        }
    }
#undef EFFECT_PUSH
    give_back(st, mark);
    if (st->word_counts[word].yields)
        effects |= PINAX_EFFECT_YIELDS;
    if (st->words[word].fails)
        effects |= PINAX_EFFECT_FAILS;
    out->pub.effects = effects;
    return PINAX_OK;
}

pinax_err pinax_word_effects(pinax_state *st, pinax_word word, pinax_effects *out) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !out || out->struct_size != sizeof *out)
        return PINAX_ERR_ARGUMENT;
    if (st->suspended || st->host_cur || st->loading) // the block above `used` belongs to the run
        return fail(st, PINAX_ERR_STATE, "a run is suspended or a host word is running");
    pnx_effects all;
    const pinax_err err = pnx_word_effects(st, word, &all);
    if (err == PINAX_OK)
        *out = all.pub;
    return err;
}

void pnx_effects_report(pinax_state *st, uint32_t module, void (*put)(void *user, const char *text, size_t len),
                        void *user) {
    for (uint32_t k = 0; st->head && k < st->head->n_words; ++k) {
        const pnx_wordrec *w = &st->words[k];
        if (w->module != module || w->name[0] == '(' || __builtin_memcmp(w->name, "test.", 5) == 0)
            continue;
        pnx_effects e;
        char        text[1024];
        size_t      n = 0;
#define PUT(s)                                                                                     \
        do {                                                                                       \
            const char *put_s = (s);                                                               \
            for (; *put_s && n + 1 < sizeof text; ++put_s)                                         \
                text[n++] = *put_s;                                                                \
        } while (0)
        PUT(w->name);
        PUT(":");
        if (pnx_word_effects(st, k, &e) != PINAX_OK) {
            PUT(" (not worked out: the block is full)\n");
            put(user, text, n);
            continue;
        }
        const char *gap = " ";
        for (unsigned list = 0; list < 2; ++list) {
            const uint32_t  count = list ? e.n_writes : e.n_reads;
            const uint16_t *all = list ? e.writes : e.reads;
            const bool      chosen = list ? e.chosen_write : e.chosen_read;
            if (!count && !chosen)
                continue;
            PUT(gap);
            PUT(list ? "writes " : "reads ");
            for (uint32_t g = 0; g < count; ++g) {
                if (g)
                    PUT(", ");
                PUT(st->globalrecs[all[g]].name);
            }
            if (chosen)
                PUT(count ? ", a table chosen at run time" : "a table chosen at run time");
            gap = "; ";
        }
        for (uint32_t m = 0; m < e.pub.n_modules && m < 16; ++m) {
            const uint32_t touch = e.pub.module_effects[m];
            PUT(gap);
            PUT(e.pub.module[m]);
            PUT(touch == (PINAX_EFFECT_READS_OUTSIDE | PINAX_EFFECT_WRITES_OUTSIDE) ? " reads and writes"
                : touch == PINAX_EFFECT_READS_OUTSIDE                               ? " reads"
                                                                                    : " writes");
            gap = "; ";
        }
        if (e.pub.n_modules > 16) {
            PUT(gap);
            PUT("more modules");
            gap = "; ";
        }
        if (e.pub.effects & PINAX_EFFECT_ANYTHING) {
            PUT(gap);
            PUT("anything (a C function)");
            gap = "; ";
        }
        if (e.pub.effects & PINAX_EFFECT_YIELDS) {
            PUT(gap);
            PUT("may yield");
            gap = "; ";
        }
        if (e.pub.effects & PINAX_EFFECT_FAILS) {
            PUT(gap);
            PUT("may fail");
            gap = "; ";
        }
        if (gap[0] == ' ')
            PUT(" none");
        PUT("\n");
#undef PUT
        put(user, text, n);
    }
}

uint32_t pnx_callers_of(const pinax_state *st, uint32_t word, uint32_t *out, uint32_t cap) {
    uint32_t n = 0;
    for (uint32_t k = 0; st->head && k < st->head->n_words; ++k) {
        if (k == word || st->words[k].name[0] == '(') // itself, the code outside definitions, value blocks
            continue;
        const uint32_t end = st->words[k].entry + st->words[k].length;
        bool calls = false;
        for (uint32_t i = st->words[k].entry; i < end && !calls;) {
            const pnx_opinfo info = opinfo[st->code[i] & 0xffu];
            calls = info.second == PNX_X_WORD && st->code[i + 1] == word;
            i += info.second ? 2u : 1u;
        }
        if (calls && n < cap)
            out[n] = k;
        n += calls;
    }
    return n;
}

pinax_err pnx_session_keep(pinax_state *st, const int64_t *ri, const pinax_str *rs) {
    st->eval_pending = false;
    const uint32_t n = st->eval_next_n;
    for (uint32_t k = 0, ns = 0; k < n; ++k) {
        if ((st->eval_next_text >> k & 1u) && rs[ns++].len > 255)
            return fail(st, PINAX_ERR_NO_ROOM, "the session stack holds a str of at most 255 bytes");
    }
    // a str left may be one the line was given, so its bytes are staged before they are written
    static_assert(sizeof st->eval_bytes == 16 * 255, "16 cells of 255 bytes");
    uint8_t staged[16][255];
    uint8_t lengths[16];
    for (uint32_t k = 0, ni = 0, ns = 0; k < n; ++k) {
        if (st->eval_next_text >> k & 1u) {
            const pinax_str s = rs[ns++];
            lengths[k] = (uint8_t)s.len;
            if (s.len)
                __builtin_memcpy(staged[k], s.ptr, s.len);
            st->eval_int[k] = 0;
        } else {
            lengths[k] = 0;
            st->eval_int[k] = ri[ni++];
        }
    }
    for (uint32_t k = 0; k < n; ++k) {
        st->eval_type[k] = st->eval_next_type[k];
        st->eval_len[k] = lengths[k];
        if (lengths[k])
            __builtin_memcpy(st->eval_bytes[k], staged[k], lengths[k]);
    }
    st->eval_n = n;
    return PINAX_OK;
}

bool pnx_tasks_alive(const pinax_state *st) {
    for (uint32_t k = 0; st->head && k < st->head->n_globals; ++k) {
        const pnx_global *g = &st->globals[k];
        for (uint32_t slot = 0; g->kind == PNX_G_TASKS && slot < g->capacity; ++slot) {
            if (((const pnx_task *)(const void *)g->ptr)[slot].state != PNX_TASK_FREE)
                return true;
        }
    }
    return false;
}

// Which words may yield (RFC-0005 section 3.5): a word that yields, runs the tasks of a set,
// calls a host word that may finish later, or calls a word that may yield. Such a word cannot
// run inside a host word: the C stack is in the way. A call through a register (a value
// block) is not followed; a yield there inside a host word stays a fault at run time.
//
// Whether word k yields on its own, and the words it calls, from one scan of its code.
static bool word_yields_itself(const pinax_state *st, uint32_t k, void (*call)(void *, uint32_t, uint32_t), void *user) {
    const uint32_t end = st->words[k].entry + st->words[k].length;
    bool yields = false;
    for (uint32_t i = st->words[k].entry; i < end;) {
        const uint32_t op = st->code[i] & 0xffu;
        const pnx_opinfo info = opinfo[op];
        const uint32_t x = info.second ? st->code[i + 1] : 0;
        yields = yields || op == PNX_TYIELD || op == PNX_TRUNALL || op == PNX_QWTAKE || op == PNX_QWPUT ||
                 ((op == PNX_HCALL || op == PNX_HCALLF) && (st->imports[x]->flags & PINAX_WORD_AWAITABLE));
        if (info.second == PNX_X_WORD && call)
            call(user, k, x);
        i += info.second ? 2u : 1u;
    }
    return yields;
}

// The callers of every word, as one array of word numbers cut by `start` (BACKLOGS R16).
typedef struct callers {
    uint32_t *start, *at, *list;
} callers;
static void callers_count(void *user, uint32_t from, uint32_t to) {
    (void)from;
    ++((callers *)user)->start[to + 1];
}
static void callers_fill(void *user, uint32_t from, uint32_t to) {
    callers *c = user;
    c->list[c->at[to]++] = from;
}

// Round after round, each over all the code, until no word gains the flag: correct, and quadratic
// in the number of words along a chain of calls. Used when the block has no room for the pass below.
static void mark_yields_slowly(pinax_state *st) {
    const pnx_head *h = st->head;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t k = 0; k < h->n_words; ++k) {
            if (st->word_counts[k].yields)
                continue;
            const uint32_t end = st->words[k].entry + st->words[k].length;
            bool yields = word_yields_itself(st, k, NULL, NULL);
            for (uint32_t i = st->words[k].entry; i < end && !yields;) {
                const uint32_t op = st->code[i] & 0xffu;
                const pnx_opinfo info = opinfo[op];
                yields = info.second == PNX_X_WORD && st->word_counts[st->code[i + 1]].yields;
                i += info.second ? 2u : 1u;
            }
            if (yields) {
                st->word_counts[k].yields = true;
                changed = true;
            }
        }
    }
}

// One scan of the code gives the words that yield on their own and who calls whom; the flag then
// spreads from those words to their callers, each word entered once: linear in code and calls.
static void mark_yields_all(pinax_state *st) {
    const pnx_head *h = st->head;
    const uint32_t n = h->n_words;
    for (uint32_t k = 0; k < n; ++k)
        st->word_counts[k].yields = false;
    const size_t mark = st->used; // the block as scratch, given back below (as check_flow does)
    callers c = {take(st, ((size_t)n + 1) * 4, 4), take(st, ((size_t)n + 1) * 4, 4), NULL};
    uint32_t *work = take(st, (size_t)n * 4, 4);
    if (!c.start || !c.at || !work) {
        give_back(st, mark);
        mark_yields_slowly(st);
        return;
    }
    uint32_t n_work = 0;
    for (uint32_t k = 0; k < n; ++k) {
        if (word_yields_itself(st, k, callers_count, &c)) {
            st->word_counts[k].yields = true;
            work[n_work++] = k;
        }
    }
    for (uint32_t k = 0; k < n; ++k) // start[k]: where the callers of word k begin
        c.start[k + 1] += c.start[k];
    c.list = take(st, (size_t)c.start[n] * 4 + 4, 4);
    if (!c.list) {
        give_back(st, mark);
        mark_yields_slowly(st);
        return;
    }
    __builtin_memcpy(c.at, c.start, ((size_t)n + 1) * 4);
    for (uint32_t k = 0; k < n; ++k)
        (void)word_yields_itself(st, k, callers_fill, &c);
    while (n_work) {
        const uint32_t w = work[--n_work];
        for (uint32_t j = c.start[w]; j < c.start[w + 1]; ++j) {
            const uint32_t caller = c.list[j];
            if (!st->word_counts[caller].yields) {
                st->word_counts[caller].yields = true;
                work[n_work++] = caller;
            }
        }
    }
    give_back(st, mark);
}

// The same over the words a load brought, from `base` on (RFC-0024 section 7.3). A word's mark depends on
// its own code, the marks of the words it calls and the AWAITABLE flag of the host words it imports. For a
// word below `base` none of those changes on a load, except through the trade of `redefine` (and the undo of
// that trade), which the loader answers with the pass above: `forward` is closed inside one source, the code
// of an earlier word cannot name a later word, `pinax_register` only appends host words, and compaction and
// images move the bytes as they are. So here a word from `base` on yields when its code does, when it calls an
// earlier word that is marked, or when it calls a word of this load that yields; the last spreads by a worklist
// over the new words only. No mark below `base` changes. With `base` 0 this is the pass above.
typedef struct newcalls {
    callers         c;      // the callers among the new words, numbered from `base`
    const pnx_counts *marks; // the marks of the earlier words
    uint32_t        base;
    bool            seeded; // the word being scanned calls an earlier word that yields
} newcalls;
static void newcalls_count(void *user, uint32_t from, uint32_t to) {
    newcalls *nc = user;
    (void)from;
    if (to >= nc->base)
        ++nc->c.start[to - nc->base + 1];
    else if (nc->marks[to].yields)
        nc->seeded = true;
}
static void newcalls_fill(void *user, uint32_t from, uint32_t to) {
    newcalls *nc = user;
    if (to >= nc->base)
        nc->c.list[nc->c.at[to - nc->base]++] = from - nc->base;
}
static void mark_yields_from(pinax_state *st, uint32_t base) {
    const pnx_head *h = st->head;
    const uint32_t n = h->n_words;
    if (base == 0 || base > n) {
        mark_yields_all(st);
        return;
    }
    const uint32_t m = n - base;
    for (uint32_t k = base; k < n; ++k)
        st->word_counts[k].yields = false;
    const size_t mark = st->used;
    newcalls nc = {{take(st, ((size_t)m + 1) * 4, 4), take(st, ((size_t)m + 1) * 4, 4), NULL}, st->word_counts, base, false};
    uint32_t *work = take(st, (size_t)m * 4, 4);
    if (!nc.c.start || !nc.c.at || !work) {
        give_back(st, mark);
        mark_yields_all(st);
        return;
    }
    uint32_t n_work = 0;
    for (uint32_t k = base; k < n; ++k) {
        nc.seeded = false;
        const bool own = word_yields_itself(st, k, newcalls_count, &nc);
        if (own || nc.seeded) {
            st->word_counts[k].yields = true;
            work[n_work++] = k - base;
        }
    }
    for (uint32_t k = 0; k < m; ++k)
        nc.c.start[k + 1] += nc.c.start[k];
    nc.c.list = take(st, (size_t)nc.c.start[m] * 4 + 4, 4);
    if (!nc.c.list) {
        give_back(st, mark);
        mark_yields_all(st);
        return;
    }
    __builtin_memcpy(nc.c.at, nc.c.start, ((size_t)m + 1) * 4);
    for (uint32_t k = base; k < n; ++k)
        (void)word_yields_itself(st, k, newcalls_fill, &nc);
    while (n_work) {
        const uint32_t w = work[--n_work];
        for (uint32_t j = nc.c.start[w]; j < nc.c.start[w + 1]; ++j) {
            const uint32_t caller = base + nc.c.list[j];
            if (!st->word_counts[caller].yields) {
                st->word_counts[caller].yields = true;
                work[n_work++] = caller - base;
            }
        }
    }
    give_back(st, mark);
}

pinax_err pinax_find(pinax_state *st, const char *name, const char *signature, uint32_t flags, pinax_word *out) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_BIT(PNX_CB_HOST)))
        return pnx_refused_in_callback(st);
    if (!st || !name || !signature || !out)
        return PINAX_ERR_ARGUMENT;
    if (flags & ~(uint32_t)PINAX_FIND_NESTED) // a flag this library does not know (RFC-0058 B4)
        return fail(st, PINAX_ERR_ARGUMENT, "pinax_find: a flag this library does not know");
    if (!st->head)
        return fail(st, PINAX_ERR_STATE, "no code loaded");
    // a plain name is a word of the first source; module.word names a word of that module
    uint32_t module = 0;
    const char *word = name;
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t k = 0; k < st->head->n_words; ++k) {
            if (st->words[k].module == module && text_equal(st->words[k].name, word)) {
                if (!text_equal(st->words[k].signature, signature)) // the text as written
                    return fail(st, PINAX_ERR_SIGNATURE, "the word has another signature");
                if ((flags & PINAX_FIND_NESTED) && st->word_counts[k].yields)
                    return fail(st, PINAX_ERR_SIGNATURE, "the word may yield, so it cannot run inside a host word");
                *out = k;
                return PINAX_OK;
            }
        }
        const char *dot = name;
        while (*dot && *dot != '.')
            ++dot;
        if (pass == 1 || !*dot)
            break;
        module = pnx_module_number(st, name, (size_t)(dot - name));
        if (module == UINT32_MAX)
            break;
        word = dot + 1;
    }
    return fail(st, PINAX_ERR_NOT_FOUND, "no such word");
}

pinax_err pinax_word_at(const pinax_state *st, uint32_t index, pinax_word_info *out) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_READERS))
        return pnx_refused_in_callback(st);
    if (!st || !out)
        return PINAX_ERR_ARGUMENT;
    for (uint32_t k = 0; st->head && k < st->head->n_words; ++k) {
        const pnx_wordrec *w = &st->words[k];
        if (w->name[0] == '(') // the code outside definitions, value blocks
            continue;
        if (index-- == 0) {
            out->word = k;
            out->module = pnx_module_name(st, w->module);
            out->name = (pinax_str){(const unsigned char *)w->name, __builtin_strlen(w->name)};
            out->signature = (pinax_str){(const unsigned char *)w->signature, __builtin_strlen(w->signature)};
            return PINAX_OK;
        }
    }
    return PINAX_ERR_NOT_FOUND;
}

// The name of an error number: a declared failure code's (RFC-0037), or one of pinax_err.
pinax_str pnx_err_label(const pinax_state *st, int64_t err) {
    if (err >= PNX_ERR_DECLARED && st->head && err - PNX_ERR_DECLARED < st->head->n_errs) {
        const pnx_sconst name = st->errs[err - PNX_ERR_DECLARED];
        return (pinax_str){st->segment[PNX_SEG_CONST] + name.offset, name.length};
    }
    uint32_t offset, length;
    pnx_err_name(err, &offset, &length);
    return (pinax_str){(const unsigned char *)pnx_static_text + offset, length};
}

// Writes where the last fault happened into st->where: "module:line: error", or "line N: error"
// for a source without a module name, or only the error when the code carries no lines.
static void fault_place(pinax_state *st, pinax_err err) {
    char  *out = st->where;
    size_t n = 0;
    const size_t cap = sizeof st->where - 1;
#define PUT(bytes, len)                                                                            \
    for (size_t put_k = 0; put_k < (size_t)(len) && n < cap; ++put_k)                              \
        out[n++] = (char)(bytes)[put_k]
    const uint32_t pc = st->fault_pc ? st->fault_pc - 1 : 0;
    uint32_t line = 0;
    for (uint32_t k = 0; k < st->head->n_lines; ++k) {
        pnx_linerec rec;
        __builtin_memcpy(&rec, st->lines + (size_t)k * sizeof rec, sizeof rec);
        if (rec.pc > pc)
            break;
        line = rec.line;
    }
    if (line) {
        const uint32_t  word = word_of_pc(st, pc);
        const pinax_str module = word == UINT32_MAX ? (pinax_str){(const unsigned char *)"", 0}
                                                    : pnx_module_name(st, st->words[word].module);
        uint8_t digits[24];
        const uint32_t count = pnx_format_int(line, digits);
        if (module.len) {
            PUT(module.ptr, module.len);
            PUT(":", 1);
        } else {
            PUT("line ", 5);
        }
        PUT(digits, count);
        PUT(": ", 2);
    }
    const pinax_str label = pnx_err_label(st, err);
    PUT(label.ptr, label.len);
#undef PUT
    out[n] = '\0';
}

// Whether the first `n` bytes of a string cell lie in memory the state knows: its block, the
// interpreter's own texts, or a host string of this run.
static bool cell_readable(const pinax_state *st, pnx_scell cell, uint32_t n) {
    if (cell.segment >= PNX_SEG_COUNT || cell.segment == PNX_SEG_EMPTY || cell.segment == PNX_SEG_DONE ||
        cell.offset > UINT32_MAX)
        return false;
    if (cell.segment == PNX_SEG_KEPT) // a host word vouched that these bytes outlive the state
        return true;
    if (cell.segment >= PNX_SEG_HOST)
        return cell.segment < PNX_SEG_HOST + st->host_segments &&
               cell.offset + n <= st->host_len[cell.segment - PNX_SEG_HOST];
    if (cell.segment == PNX_SEG_STATIC)
        return cell.offset + n <= pnx_static_len;
    const uintptr_t at = (uintptr_t)st->segment[cell.segment] + (uintptr_t)cell.offset, lo = (uintptr_t)st->block;
    return at >= lo && at <= lo + st->used && n <= lo + st->used - at;
}

// Copies the locals of the word the last fault happened in, by the local records, while the
// registers still hold them: a load that faults is undone right after, records and all.
static void fault_locals(pinax_state *st) {
    st->fault_n = st->fault_used = 0;
    int64_t *const   ibank = st->fault_ibank;
    pnx_scell *const sbank = st->fault_sbank;
    st->fault_ibank = NULL; // read once, right after the fault: an image does not carry them
    st->fault_sbank = NULL;
    if (!st->head || !st->head->n_locals || !st->head->n_words || !ibank || !sbank)
        return;
    const uint32_t pc = st->fault_pc ? st->fault_pc - 1 : 0;
    const uint32_t word = word_of_pc(st, pc);
    if (word == UINT32_MAX)
        return;
    const uint32_t at = pc - st->words[word].entry;
    for (uint32_t k = 0; k < st->head->n_locals && st->fault_n < 16; ++k) {
        pnx_localrec rec;
        __builtin_memcpy(&rec, st->localrecs + (size_t)k * sizeof rec, sizeof rec);
        if (rec.word != word || at < rec.from || at >= rec.to)
            continue;
        const uint32_t reg = (rec.bank ? st->fault_sbase : st->fault_ibase) + rec.reg;
        if (reg >= (rec.bank ? st->fault_str_slots : st->fault_int_slots))
            continue;
        const uint32_t name_len = (uint32_t)__builtin_strlen(rec.name), type_len = (uint32_t)__builtin_strlen(rec.type);
        uint32_t text_len = 0;
        pnx_scell cell = {0};
        if (rec.bank) { // the first bytes of a str, when they are bytes this state can vouch for: the
            // local records are not checked against the code, so the register may hold a cell left
            // by an earlier run (whose host string may be gone)
            cell = sbank[reg];
            text_len = cell.length < 32 ? cell.length : 32;
            if (!cell_readable(st, cell, text_len))
                text_len = 0;
        }
        if (name_len + type_len + text_len > sizeof st->fault_pool - st->fault_used)
            break;
        struct pnx_faultlocal *out = &st->fault_locals[st->fault_n++];
        uint8_t *pool = st->fault_pool;
        *out = (struct pnx_faultlocal){.name = (uint16_t)st->fault_used, .name_len = (uint8_t)name_len,
                                       .type = (uint16_t)(st->fault_used + name_len), .type_len = (uint8_t)type_len,
                                       .text = (uint16_t)(st->fault_used + name_len + type_len),
                                       .text_len = (uint16_t)text_len, .kind = rec.kind,
                                       .i = rec.bank ? 0 : ibank[reg]};
        __builtin_memcpy(pool + out->name, rec.name, name_len);
        __builtin_memcpy(pool + out->type, rec.type, type_len);
        if (text_len)
            __builtin_memcpy(pool + out->text, st->segment[cell.segment] + cell.offset, text_len);
        st->fault_used += name_len + type_len + text_len;
    }
}

// ---- the calls of a fault, the places a failure passed (RFC-0061) ----------------------------------------------
// What a fault leaves is only numbers: the place of the fault and the places the calls around it go on at, read from the
// frames that are there anyway. Names and lines are found when someone asks, or when the run ends.

static void calls_put(pnx_calls *c, uint32_t at) {
    if (c->n < PNX_CALLS_IN + PNX_CALLS_OUT) {
        c->at[c->n++] = at;
        return;
    }
    for (uint32_t k = PNX_CALLS_IN; k + 1 < PNX_CALLS_IN + PNX_CALLS_OUT; ++k) // the outermost so far move down
        c->at[k] = c->at[k + 1];
    c->at[PNX_CALLS_IN + PNX_CALLS_OUT - 1] = at;
    ++c->skipped;
}

// The word the call that goes on at `at` was made of, NONE when the instruction names none (a call through a value).
static uint32_t called_at(const pinax_state *st, uint32_t at) {
    return at >= 2 && at <= st->head->n_code && (st->code[at - 2] & 0xffu) == PNX_CALL ? st->code[at - 1] : UINT32_MAX;
}

// The word that runs at `depth` of a run, told by the call that began it; `nest` is the innermost word a host runs there.
static uint32_t word_at_depth(const pinax_state *st, const pnx_task *t, const pnx_frame *ctrl, uint32_t depth,
                              const struct pnx_nest *nest) {
    uint32_t word = UINT32_MAX;
    if (nest && nest->task == t && nest->depth == depth)
        word = nest->word;
    else if (depth)
        word = called_at(st, ctrl[depth - 1].pc);
    else if (!t)
        word = st->top_word;
    return word < PNX_CALLS_NONE ? word : PNX_CALLS_NONE;
}

static void calls_of(const pinax_state *st, pnx_calls *out, const pnx_task *t, const pnx_frame *ctrl, uint32_t depth,
                     const struct pnx_nest **nest) {
    for (;;) {
        for (; *nest && (*nest)->task == t && (*nest)->depth == depth; *nest = (*nest)->outer)
            calls_put(out, word_at_depth(st, t, ctrl, depth, (*nest)->outer) | PNX_CALLS_HOST); // it called the host function
        if (!depth)
            return;
        calls_put(out, ctrl[--depth].pc);
    }
}

// The calls of the run that stands at `first` (a place, or a word and PNX_CALLS_HOST).
static void calls_read(const pinax_state *st, pnx_calls *out, uint32_t first, uint32_t depth) {
    const struct pnx_nest *nest = st->nests;
    out->n = out->skipped = 0;
    out->top = st->top_word;
    calls_put(out, first);
    calls_of(st, out, st->task, st->ctrl, depth, &nest);
    for (const pnx_task *t = st->task; t; t = t->parent) { // who resumed it, and what called that
        const pnx_context *c = t->parent ? &t->parent->ctx : &st->main;
        calls_put(out, (c->pc + (c->resume_dst == UINT32_MAX)) | PNX_CALLS_TASK); // run_all goes on at itself
        calls_of(st, out, t->parent, c->ctrl, c->depth, &nest);
    }
}

void pnx_calls_note(pinax_state *st, uint32_t at, uint32_t depth) {
    calls_read(st, &st->calls, at, depth);
    st->calls_text.kept = false;
}

typedef struct call_seen {
    pinax_str module, word;
    uint32_t  line, kind, skipped;
} call_seen;

static uint32_t line_of_pc(const pinax_state *st, uint32_t pc) { // the records are in the order of the code
    uint32_t lo = 0, hi = st->head->n_lines;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        pnx_linerec    rec;
        __builtin_memcpy(&rec, st->lines + (size_t)mid * sizeof rec, sizeof rec);
        if (rec.pc > pc)
            hi = mid;
        else
            lo = mid + 1;
    }
    pnx_linerec rec = {0};
    if (lo)
        __builtin_memcpy(&rec, st->lines + (size_t)(lo - 1) * sizeof rec, sizeof rec);
    return rec.line;
}

static call_seen call_at(const pinax_state *st, uint32_t word, uint32_t line, uint32_t kind) {
    call_seen c = {{(const unsigned char *)"", 0}, {(const unsigned char *)"", 0}, line, kind, 0};
    if (word < st->head->n_words) {
        const char *name = st->words[word].name;
        c.module = pnx_module_name(st, st->words[word].module);
        c.word = (pinax_str){(const unsigned char *)name, __builtin_strlen(name)};
        if (text_equal(name, PNX_LOAD_WORD) && kind != PINAX_FRAME_TASK) { // outside definitions, a line of a session
            c.kind = PINAX_FRAME_TOP;
            c.word = (pinax_str){(const unsigned char *)"", 0};
        }
    }
    return c;
}

// A word that may have given its frame to another by a tail call: which one runs in it cannot be told without a place.
static bool has_tail_call(const pinax_state *st, uint32_t word) {
    if (word >= st->head->n_words)
        return false;
    const pnx_wordrec *rec = &st->words[word];
    for (uint32_t k = rec->entry; k < rec->entry + rec->length && k < st->head->n_code;
         k += pnx_ops_info[st->code[k] & 0xffu].second ? 2u : 1u)
        if ((st->code[k] & 0xffu) == PNX_TCALL)
            return true;
    return false;
}

// Frame `index` of the places; false past the last.
static bool call_frame(const pinax_state *st, const uint32_t *at, uint32_t n, uint32_t gap_at, uint32_t skipped, bool calls, uint32_t top,
                       uint32_t index, call_seen *out) {
    uint32_t seen = 0, inner = UINT32_MAX;
    for (uint32_t k = 0; k < n; ++k) {
        const bool     task = (at[k] & PNX_CALLS_TASK) != 0;
        const uint32_t place = at[k] & ~PNX_CALLS_TASK;
        if (skipped && k == gap_at) {
            if (seen++ == index) {
                *out = (call_seen){{(const unsigned char *)"", 0}, {(const unsigned char *)"", 0}, 0, PINAX_FRAME_SKIPPED, skipped};
                return true;
            }
            inner = UINT32_MAX;
        }
        if (calls && k && !task && !(at[k] & PNX_CALLS_HOST) && inner != UINT32_MAX) { // the frame before was called from here, or by a tail call since
            const uint32_t called = called_at(st, place);
            if (called != UINT32_MAX && called != inner && seen++ == index) {
                *out = call_at(st, called, 0, PINAX_FRAME_TAIL);
                return true;
            }
        }
        if (!task && (at[k] & PNX_CALLS_HOST) != 0) {
            const uint32_t host_word = at[k] & PNX_CALLS_NONE;
            if (seen++ == index) {
                *out = call_at(st, host_word, 0, has_tail_call(st, host_word) ? PINAX_FRAME_TAIL : PINAX_FRAME_CALL);
                return true;
            }
            inner = host_word < st->head->n_words && !has_tail_call(st, host_word) ? host_word : UINT32_MAX;
            continue;
        }
        const uint32_t word = place ? word_of_pc(st, place - 1) : UINT32_MAX;
        if (seen++ == index) {
            *out = call_at(st, word, place ? line_of_pc(st, place - 1) : 0, task ? PINAX_FRAME_TASK : PINAX_FRAME_CALL);
            return true;
        }
        inner = word;
    }
    if (calls && n && inner != UINT32_MAX && top < st->head->n_words && inner != top && seen == index) { // the run's own word called it so
        *out = call_at(st, top, 0, PINAX_FRAME_TAIL);
        return true;
    }
    return false;
}

// The places the last failure passed, in their order.
static uint32_t fail_places(const pinax_state *st, uint32_t at[PNX_FAIL_KEPT], uint32_t *skipped) {
    enum { HALF = PNX_FAIL_KEPT / 2 };
    const uint32_t n = st->fail_n;
    *skipped = n > PNX_FAIL_KEPT ? n - PNX_FAIL_KEPT : 0;
    const uint32_t kept = n > PNX_FAIL_KEPT ? PNX_FAIL_KEPT : n;
    for (uint32_t k = 0; k < kept; ++k) {
        const uint32_t number = k < HALF || n <= PNX_FAIL_KEPT ? k : n - PNX_FAIL_KEPT + k;
        at[k] = st->fail_at[number < HALF ? number : HALF + number % HALF];
    }
    return kept;
}

static bool live_frame(const pinax_state *st, uint32_t which, uint32_t index, call_seen *out) {
    if (which == PINAX_TRACE_FAULT)
        return call_frame(st, st->calls.at, st->calls.n, PNX_CALLS_IN, st->calls.skipped, true, st->calls.top, index, out);
#if defined(PINAX_NO_FAILURE_TRACE)
    return false;
#endif
    uint32_t       at[PNX_FAIL_KEPT], skipped;
    const uint32_t n = fail_places(st, at, &skipped);
    return call_frame(st, at, n, PNX_FAIL_KEPT / 2, skipped, false, 0, index, out);
}

static uint16_t calls_text(pinax_state *st, pinax_str text) { // in the pool, once; place 0 is the empty text
    char *const pool = st->calls_text.pool;
    for (uint32_t at = 0; at < st->calls_text.used; at += (uint32_t)__builtin_strlen(pool + at) + 1)
        if (__builtin_strlen(pool + at) == text.len && __builtin_memcmp(pool + at, text.ptr, text.len) == 0)
            return (uint16_t)at;
    if (text.len + 1 > sizeof st->calls_text.pool - st->calls_text.used)
        return 0;
    const uint16_t at = st->calls_text.used;
    __builtin_memcpy(pool + at, text.ptr, text.len);
    pool[at + text.len] = 0;
    st->calls_text.used = (uint16_t)(at + text.len + 1);
    return at;
}

// What the frames say, kept as text at the end of a run: the code they are of may be gone after a load that is undone.
static void calls_keep(pinax_state *st) {
    const uint32_t most = sizeof st->calls_text.frames / sizeof st->calls_text.frames[0];
    uint32_t       n = 0;
    call_seen      c;
    st->calls_text.pool[0] = 0;
    st->calls_text.used = 1;
    st->calls_text.skipped = st->calls.skipped;
    st->calls_text.fail_skipped = st->fail_n > PNX_FAIL_KEPT ? st->fail_n - PNX_FAIL_KEPT : 0;
    for (uint32_t which = PINAX_TRACE_FAULT; which <= PINAX_TRACE_FAILURE; ++which) {
        const uint32_t from = n;
        for (uint32_t k = 0; n < most && live_frame(st, which, k, &c); ++k, ++n) {
            st->calls_text.frames[n].module = calls_text(st, c.module);
            st->calls_text.frames[n].word = calls_text(st, c.word);
            st->calls_text.frames[n].line = (c.line & 0x1fffffffu) | c.kind << 29;
        }
        *(which == PINAX_TRACE_FAULT ? &st->calls_text.n_fault : &st->calls_text.n_failure) = (uint16_t)(n - from);
    }
    st->calls_text.kept = st->calls_text.fail_kept = true;
}

// Where a run stands: suspended, or inside the host function it called (which the frames around it tell; the line of the
// innermost is not known, since a host call writes no place).
static bool now_frame(const pinax_state *st, uint32_t index, call_seen *out) {
    pnx_calls now;
    if (st->suspended && !st->host_cur)
        calls_read(st, &now, st->pc + !st->waiting, st->depth); // at the CHECK it stopped before; past the host call it waits for
    else if (st->callback == PNX_CB_HOST && st->host_cur)
        calls_read(st, &now, word_at_depth(st, st->task, st->ctrl, st->depth, st->nests) | PNX_CALLS_HOST, st->depth);
    else
        return false;
    return call_frame(st, now.at, now.n, PNX_CALLS_IN, now.skipped, true, now.top, index, out);
}

pinax_err pinax_trace_frame(const pinax_state *state, uint32_t which, uint32_t index, pinax_frame *out) {
    if (!PNX_CB_ALLOWS_OR_NULL(state, PNX_CB_READERS))
        return pnx_refused_in_callback(state);
    if (!state || !out || out->struct_size != sizeof *out || which > PINAX_TRACE_NOW)
        return PINAX_ERR_ARGUMENT;
    call_seen c = {0};
    bool      found;
    if (which == PINAX_TRACE_NOW) {
        found = state->head && now_frame(state, index, &c);
    } else if (which == PINAX_TRACE_FAULT ? state->calls_text.kept : state->calls_text.fail_kept) {
        const uint32_t n = which == PINAX_TRACE_FAULT ? state->calls_text.n_fault : state->calls_text.n_failure;
        found = index < n;
        if (found) {
            const uint32_t k = which == PINAX_TRACE_FAULT ? index : state->calls_text.n_fault + index;
            const char    *module = state->calls_text.pool + state->calls_text.frames[k].module;
            const char    *word = state->calls_text.pool + state->calls_text.frames[k].word;
            c = (call_seen){{(const unsigned char *)module, __builtin_strlen(module)}, {(const unsigned char *)word, __builtin_strlen(word)},
                            state->calls_text.frames[k].line & 0x1fffffffu, state->calls_text.frames[k].line >> 29, 0};
            if (c.kind == PINAX_FRAME_SKIPPED)
                c.skipped = which == PINAX_TRACE_FAULT ? state->calls_text.skipped : state->calls_text.fail_skipped;
        }
    } else {
        found = state->head && live_frame(state, which, index, &c);
    }
    if (!found)
        return PINAX_ERR_NOT_FOUND;
    *out = (pinax_frame){sizeof *out, c.module, c.word, c.line, c.kind, c.skipped, 0};
    return PINAX_OK;
}

// A TRACE instruction at code word `pc - 1`: the locals of the word are copied as at a fault (the
// host reads them with pinax_fault_local) and the host is told the line and the word.
int pnx_trace_note(pinax_state *st, uint32_t pc, uint32_t ibase, uint32_t sbase, uint32_t line) {
    st->fault_pc = pc;
    st->fault_ibase = ibase;
    st->fault_sbase = sbase;
    pnx_fault_banks(st);
    fault_locals(st);
    const uint32_t word = word_of_pc(st, pc - 1);
    const char *name = word == UINT32_MAX ? "" : st->words[word].name;
    int stop = 0;
    PNX_CALL_OUT(st, PNX_CB_TRACE,
                 stop = st->trace(st->trace_user, line, (pinax_str){(const unsigned char *)name, __builtin_strlen(name)}));
    return stop;
}

void pinax_set_trace(pinax_state *st, int (*trace)(void *user, uint32_t line, pinax_str word), void *user) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0)) {
        (void)pnx_refused_in_callback(st);
        return;
    }
    if (st)
        st->trace = trace, st->trace_user = user;
}

void pnx_note_task_fault(pinax_state *st, pinax_err err) {
    char kept[sizeof st->where];
    __builtin_memcpy(kept, st->where, sizeof kept);
    fault_place(st, err);
    __builtin_memcpy(st->task_where, st->where, sizeof st->task_where);
    __builtin_memcpy(st->where, kept, sizeof kept); // the run's own fault text is not this
    fault_locals(st);
    calls_keep(st);
    ++st->task_faults;
    st->task_fault_kept = true;
    if (st->on_task_fault) {
        const pinax_task_fault fault = {err, st->task ? st->task->tag : 0,
                                        {(const unsigned char *)st->task_where, __builtin_strlen(st->task_where)}};
        PNX_CALL_OUT(st, PNX_CB_TASK_FAULT, st->on_task_fault(st->on_task_fault_user, st, &fault));
    }
    st->calls_text.fail_kept = false; // the run goes on
}

pinax_err pinax_capacity(pinax_state *st, const char *name, uint32_t value) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !name || value < 1 || value > 0x7fffffffu)
        return PINAX_ERR_ARGUMENT;
    const size_t len = __builtin_strlen(name);
    if (len == 0 || len >= sizeof st->capacities[0].name)
        return PINAX_ERR_ARGUMENT;
    if (st->loading || st->host_cur)
        return fail(st, PINAX_ERR_STATE, "a capacity is given before the load that uses it");
    uint32_t k = 0;
    while (k < st->n_capacities && __builtin_strcmp(st->capacities[k].name, name) != 0)
        ++k;
    if (k == st->n_capacities) {
        if (k == sizeof st->capacities / sizeof st->capacities[0])
            return fail(st, PINAX_ERR_NO_ROOM, "at most 16 capacities are given");
        __builtin_memcpy(st->capacities[k].name, name, len + 1);
        ++st->n_capacities;
    }
    st->capacities[k].value = value;
    return PINAX_OK;
}

pinax_err pinax_on_task_fault(pinax_state *st, pinax_task_fault_fn fn, void *user) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st)
        return PINAX_ERR_ARGUMENT;
    st->on_task_fault = fn;
    st->on_task_fault_user = fn ? user : NULL;
    return PINAX_OK;
}

uint64_t pinax_task_faults(const pinax_state *st, pinax_str *last) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_READERS)) {
        (void)pnx_refused_in_callback(st);
        return 0;
    }
    if (!st)
        return 0;
    if (last)
        *last = (pinax_str){(const unsigned char *)st->task_where, __builtin_strlen(st->task_where)};
    return st->task_faults;
}


static pinax_err deliver(pinax_state *st, pinax_err err, const pinax_args *results) {
    if (err == PINAX_OK && !st->task_fault_kept) {
        st->fault_n = 0;
        st->calls.n = 0;
        st->calls_text.kept = false;
    }
    if (err != PINAX_SUSPENDED && err != PINAX_WAITING)
        st->task_fault_kept = false;
    if (err != PINAX_OK) {
        if (err != PINAX_SUSPENDED && err != PINAX_WAITING) {
            fault_locals(st);
            calls_keep(st);
            fault_place(st, err);
            st->error_text = st->where;
            handles_close(st, st->run_serial); // what this run opened and still holds
        }
        return err;
    }
    const pnx_counts n = st->word_counts[st->top_word];
    if (st->loading && st->eval_pending) { // a line of a session that was suspended: what it left stays
        int64_t   ri[16];
        pinax_str rs[16];
        for (uint32_t k = 0; k < n.int_results && k < 16; ++k)
            ri[k] = st->ibank[k];
        for (uint32_t k = 0; k < n.str_results && k < 16; ++k)
            rs[k] = (pinax_str){st->segment[st->sbank[k].segment] + st->sbank[k].offset, st->sbank[k].length};
        const pinax_err kept = pnx_session_keep(st, ri, rs);
        if (kept != PINAX_OK)
            return kept;
    }
    if (st->loading && !results)
        return PINAX_OK; // a line of a session that was suspended: shown through pinax_eval_value
    if ((n.int_results && !(results && results->ri)) || (n.str_results && !(results && results->rs)))
        return fail(st, PINAX_ERR_ARGUMENT, "no place given for the results");
    for (uint32_t k = 0; k < n.int_results; ++k)
        results->ri[k] = st->ibank[k];
    for (uint32_t k = 0; k < n.str_results; ++k) {
        results->rs[k].ptr = st->segment[st->sbank[k].segment] + st->sbank[k].offset;
        results->rs[k].len = st->sbank[k].length;
    }
    return PINAX_OK;
}

// A word run from inside a host word (the host word was itself called by a running word). The
// word gets its window above the slots of that call and runs to its end here: it cannot be
// suspended, since the C stack of the host word is in the way.
static pinax_err run_nested(pinax_state *st, pinax_word word, const pinax_args *args) {
    const pnx_wordrec *rec = &st->words[word];
    const pnx_counts n = st->word_counts[word];
    if (n.yields)
        return fail(st, PINAX_ERR_SIGNATURE, "the word may yield, so it cannot run inside a host word");
    const pnx_host *const host = st->host_cur;
    int64_t *const   host_ia = st->host_ia;
    pnx_scell *const host_sa = st->host_sa;
    const uint32_t ibase = (uint32_t)(host_ia - st->ibank) + host->counts.int_args + host->counts.int_results;
    const uint32_t sbase = (uint32_t)(host_sa - st->sbank) + host->counts.str_args + host->counts.str_results;
    if (st->depth >= st->depth_max || ibase + rec->int_cells > st->int_slots ||
        sbase + rec->str_cells > st->str_slots)
        return fail(st, PINAX_ERR_DEPTH, "the word's window does not fit the banks");
    pnx_task *const task = st->task;
    pnx_context outer; // where the run goes back to, whatever task that word resumes and leaves
    pnx_ctx_save(st, &outer);
    for (uint32_t k = 0; k < n.int_args; ++k)
        st->ibank[ibase + k] = args->i[k];
    for (uint32_t k = 0; k < n.str_args; ++k) { // the bytes move into the region: they may not outlive the call
        if (args->s[k].len > UINT32_MAX)
            return fail(st, PINAX_ERR_ARGUMENT, "a string argument is longer than 4 GiB");
        uint8_t *copy = pnx_region_alloc(st, args->s[k].len);
        if (!copy)
            return fail(st, PINAX_ERR_FULL, "the region has no room for the string arguments");
        if (args->s[k].len)
            __builtin_memcpy(copy, args->s[k].ptr, args->s[k].len);
        st->sbank[sbase + k] = (pnx_scell){PNX_SEG_REGION, (uint32_t)args->s[k].len, (uint64_t)(copy - st->region)};
    }
    if (ibase + rec->int_cells > st->int_peak)
        st->int_peak = ibase + rec->int_cells;
    if (sbase + rec->str_cells > st->str_peak)
        st->str_peak = sbase + rec->str_cells;
    const uint32_t pc = st->pc, int_base = st->int_base, str_base = st->str_base, floor = st->depth_floor;
    const uint32_t depth = st->depth;
    const pinax_err outer_fail = st->fail;
    const bool ends_task = st->ends_task;
    const uint32_t region_floor = st->region_floor, serial = st->fail_serial;
    const struct pnx_nest nest = {st->nests, task, depth, word};
    st->nests = &nest;
    st->ends_task = false; // this word returns to the host word, whatever runs around it
    st->region_floor = st->region_used; // nor does it cut the region below its arguments
    st->pc = rec->entry;
    st->int_base = ibase;
    st->str_base = sbase;
    st->depth_floor = depth;
    st->fail = PINAX_ERR_FAILED;
    ++st->nest;
    pinax_err err = pnx_run_code(st);
    --st->nest;
    st->nests = nest.outer;
    st->host_cur = host; // the host words that word called have come and gone
    st->host_ia = host_ia;
    st->host_sa = host_sa;
    if (err == PINAX_SUSPENDED) { // the budget ran out: this run ends, and the host word says so
        st->suspended = false;
        st->error_text = "the instruction budget ran out in a word run from a host word";
        err = PINAX_ERR_INTERRUPTED;
    }
    if (st->task != task) // it ended inside a task it resumed: those tasks end, and the run is put back
        pnx_tasks_unwind(st, task, &outer);
    st->region_floor = region_floor;
    st->pc = pc;
    st->int_base = int_base;
    st->str_base = str_base;
    st->depth_floor = floor;
    st->depth = depth;
    st->fail = outer_fail;
    if (st->fail_serial != serial) // a failure of that word is not the one around it
        PNX_FAIL_BEGINS(st);
    st->ends_task = ends_task;
    if (err != PINAX_OK)
        return err;
    if ((n.int_results && !(args && args->ri)) || (n.str_results && !(args && args->rs)))
        return fail(st, PINAX_ERR_ARGUMENT, "no place given for the results");
    for (uint32_t k = 0; k < n.int_results; ++k)
        args->ri[k] = st->ibank[ibase + k];
    for (uint32_t k = 0; k < n.str_results; ++k) {
        const pnx_scell cell = st->sbank[sbase + k];
        args->rs[k].ptr = st->segment[cell.segment] + cell.offset;
        args->rs[k].len = cell.length;
    }
    return PINAX_OK;
}

static pinax_err hosts_given(pinax_state *st);

pinax_err pinax_run(pinax_state *st, pinax_word word, const pinax_args *args) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_BIT(PNX_CB_HOST)))
        return pnx_refused_in_callback(st);
    if (!st)
        return PINAX_ERR_ARGUMENT;
    if (!st->head || st->suspended)
        return fail(st, PINAX_ERR_STATE, "no code loaded, or a suspended run must be resumed first");
    if (st->frozen && !st->host_cur)
        return fail(st, PINAX_ERR_STATE, "the state lent a global with pinax_share: it does not run any more");
    if (hosts_given(st) != PINAX_OK)
        return PINAX_ERR_NOT_FOUND;
    if (!st->load_runs && !st->host_cur) { // the code of a load runs before the host can share anything
        for (uint32_t k = 0; k < st->head->n_globals; ++k) {
            if (st->globals[k].shared && st->globals[k].ptr == (const uint8_t *)no_storage)
                return fail(st, PINAX_ERR_NOT_FOUND, "a shared global is not given yet: pinax_share");
        }
    }
    if (word >= st->head->n_words)
        return fail(st, PINAX_ERR_ARGUMENT, "not a word of this state");
    const pnx_wordrec *rec = &st->words[word];
    const pnx_counts n = st->word_counts[word];
    if ((n.int_args && !(args && args->i)) || (n.str_args && !(args && args->s)))
        return fail(st, PINAX_ERR_ARGUMENT, "arguments missing");
    if (takes_index(rec->signature))
        return fail(st, PINAX_ERR_ARGUMENT, "a procedure that takes an index is called from the program, not by the host");
    if (n.int_args) { // an argument of a narrow type must be a value of it (RFC-0025)
        uint8_t aw[PNX_MAX_WIDTHS], rw[PNX_MAX_WIDTHS];
        if (pnx_signature_widths(rec->signature, aw, rw)) {
            for (uint32_t k = 0; k < n.int_args && k < PNX_MAX_WIDTHS; ++k) {
                if (!pnx_width_holds(args->i[k], aw[k]))
                    return fail(st, PINAX_ERR_ARGUMENT, "an argument lies outside the range of its narrow integer type");
            }
        }

    }
    if (st->host_cur)
        return run_nested(st, word, args);
    if (rec->int_cells > st->int_slots || rec->str_cells > st->str_slots)
        return fail(st, PINAX_ERR_DEPTH, "the word's window does not fit the banks");

    if (st->region_used > st->region_peak)
        st->region_peak = st->region_used;
    if (rec->int_cells > st->int_peak)
        st->int_peak = rec->int_cells;
    if (rec->str_cells > st->str_peak)
        st->str_peak = rec->str_cells;
    st->region_used = 0; // results of the previous run end here
    st->ptn = (pnx_ptn_found){0}; // and its last match: a capture is a view of what that run matched
    st->host_segments = n.str_args;
    for (uint32_t k = 0; k < n.int_args; ++k)
        st->ibank[k] = args->i[k];
    for (uint32_t k = 0; k < n.str_args; ++k) {
        if (args->s[k].len > UINT32_MAX)
            return fail(st, PINAX_ERR_ARGUMENT, "a string argument is longer than 4 GiB");
        st->segment[PNX_SEG_HOST + k] = args->s[k].len ? args->s[k].ptr : empty_bytes;
        st->host_len[k] = (uint32_t)args->s[k].len;
        st->sbank[k] = (pnx_scell){PNX_SEG_HOST + k, (uint32_t)args->s[k].len, 0};
    }
    st->top_word = word;
    if (++st->run_serial == 0)
        st->run_serial = 1;
    st->pc = rec->entry;
    st->int_base = st->str_base = st->depth = st->depth_floor = 0;
    st->region_floor = 0;
    st->ends_task = false;
    st->resume_dst = UINT32_MAX;
    st->left = st->budget ? st->budget : st->turn_limits ? UINT64_MAX : 0; // a turn limit counts `left`
    st->counted = st->budget || st->turn_limits;
    st->charge = 0;
    st->fail = PINAX_ERR_FAILED;
    PNX_FAIL_BEGINS(st);
    st->calls_text.fail_kept = false;
    return deliver(st, pnx_run_code(st), args);
}

pinax_err pinax_resume(pinax_state *st, const pinax_args *results) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st)
        return PINAX_ERR_ARGUMENT;
    if (!st->suspended || st->host_cur)
        return fail(st, PINAX_ERR_STATE, "nothing is suspended");
    if (hosts_given(st) != PINAX_OK)
        return PINAX_ERR_NOT_FOUND;
    if (st->main_wait.token)
        return PINAX_WAITING; // the operation the main run waits for has not been completed
    st->left = st->budget > st->owed ? st->budget : st->owed;
    if (!st->budget && st->turn_limits)
        st->left = UINT64_MAX;
    st->counted = st->budget || st->turn_limits;
    st->left = pnx_turns_again(st, st->left); // a task with a turn limit runs on with what is left of its turn
    st->waiting = false;
    st->owed = 0;
    pinax_err run = st->main_fault;
    st->main_fault = PINAX_OK;
    if (run != PINAX_OK) { // the operation failed and the word that called it has no `or fail`
        st->suspended = false;
        st->fault_pc = st->pc;
        st->fault_ibase = st->int_base;
        st->fault_sbase = st->str_base;
        pnx_fault_banks(st);
        pnx_calls_note(st, st->pc, st->depth);
        if (st->task)
            pnx_tasks_abort(st);
    } else {
        run = pnx_run_code(st);
    }
    const pinax_err err = deliver(st, run, results);
    if (st->loading && err != PINAX_SUSPENDED && err != PINAX_WAITING) { // the load ends here: done, or failed and undone
        st->loading = false;
        if (st->barrier) // the end of load code, or of a session line, is a dot (RFC-0040 part F)
            PNX_CALL_OUT(st, PNX_CB_BARRIER, st->barrier(st->barrier_user));
        st->eval_pending = false; // a line that failed leaves the session stack as it was
        if (err != PINAX_OK) {
            const char *text = st->error_text;
            const pnx_program before = st->before_load;
            pnx_program_restore(st, &before);
            st->error_text = text;
        } else {
            pnx_load_done(st);
        }
    }
    return err;
}

pinax_err pinax_abort(pinax_state *st) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st)
        return PINAX_ERR_ARGUMENT;
    if (!st->suspended || st->host_cur)
        return fail(st, PINAX_ERR_STATE, "nothing is suspended");
    st->suspended = false;
    st->waiting = false;
    st->owed = 0;
    st->main_fault = PINAX_OK;
    pnx_tasks_abort(st); // back to the main run; every task is freed, every token forgotten
    handles_close(st, st->run_serial);
    st->fault_n = 0;
    st->calls.n = st->fail_n = 0;
    st->calls_text.kept = st->calls_text.fail_kept = false;
    if (st->loading) { // a load whose code ran out of budget: undone, as a failed load is
        st->loading = false;
        st->eval_pending = false;
        const pnx_program before = st->before_load;
        pnx_program_restore(st, &before);
    }
    st->error_text = "the run was abandoned";
    return PINAX_OK;
}

void pinax_set_budget(pinax_state *st, uint64_t instructions) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0)) {
        (void)pnx_refused_in_callback(st);
        return;
    }
    st->budget = instructions;
}

void pinax_stats_get(const pinax_state *st, pinax_stats *out) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_READERS)) {
        (void)pnx_refused_in_callback(st);
        return;
    }
    if (!st || !out)
        return;
    const size_t size = out->struct_size;
    if (size != sizeof *out) { // a size this library does not know (RFC-0058 B2, D0116 (3))
        out->struct_size = 0;
        (void)fail((pinax_state *)st, PINAX_ERR_ARGUMENT, "pinax_stats_get: a struct_size this library does not know");
        return;
    }
    __builtin_memset(out, 0, sizeof *out);
    out->struct_size = size;
    out->depth_peak = st->depth_peak;
    out->int_slots_peak = st->int_peak;
    out->str_slots_peak = st->str_peak;
    out->region_bytes_peak = st->region_used > st->region_peak ? st->region_used : st->region_peak;
    out->handles_peak = st->handles_peak;
    out->instructions = st->instructions; // an upper bound, see CHECK
    out->block_bytes_used = st->used;
}

// ---- host memory as globals ---------------------------------------------------------------

// The storage of a global declared `bound`: a scalar, an array (of integers, of str(N), of
// records) or a buffer. A buffer's memory begins with its length, a uint64_t, and its declared
// bytes follow.
// A run is suspended, waits, or a host word of it is running: the storage of its globals stays.
static bool run_unfinished(const pinax_state *st) {
    return st->host_cur || st->nest || st->suspended || st->loading;
}

pinax_err pinax_bind(pinax_state *st, const char *global, void *memory, size_t bytes) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !global || !memory)
        return PINAX_ERR_ARGUMENT;
    if (!st->head)
        return fail(st, PINAX_ERR_STATE, "no code loaded");
    if (run_unfinished(st)) // a view the run holds may point into the storage the host takes back
        return fail(st, PINAX_ERR_STATE, "a run of the state is not finished");
    const pnx_globalrec *recs = st->globalrecs;
    for (uint32_t k = 0; k < st->head->n_globals; ++k) {
        if (!text_equal(recs[k].name, global))
            continue;
        pnx_global *g = &st->globals[k];
        if ((recs[k].reserved & 0xffu) != 2)
            return fail(st, PINAX_ERR_STATE, "the script did not declare this global bound");
        if (st->frozen)
            return fail(st, PINAX_ERR_STATE, "the state lent a global with pinax_share: its storage stays");
        const size_t want = g->kind == PNX_G_INT                          ? 8
                            : g->kind == PNX_G_ARRAY || g->kind == PNX_G_TABLE ? (size_t)g->capacity * g->elem_bytes
                            : g->kind == PNX_G_BUFFER                      ? (size_t)g->capacity + 8
                                                                           : 0;
        if (!want)
            return fail(st, PINAX_ERR_STATE, "a global of this kind cannot be bound");
        if (bytes != want)
            return fail(st, PINAX_ERR_ARGUMENT, "the memory does not have the declared size");
        if (g->kind == PNX_G_BUFFER) { // a length the host left there must fit
            uint64_t used;
            __builtin_memcpy(&used, memory, 8);
            if (used > g->capacity)
                return fail(st, PINAX_ERR_ARGUMENT, "the buffer's length is more than its declared size");
        }
        g->ptr = memory;
        return PINAX_OK;
    }
    return fail(st, PINAX_ERR_NOT_FOUND, "no such global");
}

// The record of the global named `name`, or NULL.
static const pnx_globalrec *global_rec(const pinax_state *st, const char *name, uint32_t *index) {
    const pnx_globalrec *recs = st->globalrecs;
    for (uint32_t k = 0; k < st->head->n_globals; ++k) {
        if (text_equal(recs[k].name, name)) {
            *index = k;
            return &recs[k];
        }
    }
    return NULL;
}

// Points shared global `ti` at storage that stays as it is. An index of a table given anew no
// longer fits that table: it waits to be given again.
static void give_shared(pinax_state *st, uint32_t ti, uint8_t *ptr, uint32_t length, uint32_t head, uint32_t capacity) {
    pnx_global *t = &st->globals[ti];
    const bool  index = t->kind == PNX_G_INDEX;
    t->ptr = ptr;
    t->length = length;
    t->head = head;
    t->capacity = index ? capacity : t->capacity;
    for (uint32_t k = 0; !index && k < st->head->n_globals; ++k) {
        pnx_global *x = &st->globals[k];
        if (x->kind == PNX_G_INDEX && x->shared && (x->key & 0xfffu) == ti)
            unshared(x);
    }
}

// RFC-0020 section 4: the target's declaration, written `shared`, reads the source's storage.
pinax_err pinax_share(pinax_state *st, const char *global, pinax_state *source, const char *from) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!PNX_CB_ALLOWS_OR_NULL(source, 0)) // the lending state is in a callback of its own
        return pnx_refused_in_callback(source);
    if (!st || !global || !source || !from || st == source)
        return PINAX_ERR_ARGUMENT;
    if (!st->head || !source->head)
        return fail(st, PINAX_ERR_STATE, "no code loaded");
    if (run_unfinished(st) || run_unfinished(source))
        return fail(st, PINAX_ERR_STATE, "a run of one of the states is not finished");
    uint32_t             ti, si;
    const pnx_globalrec *trec = global_rec(st, global, &ti), *srec = global_rec(source, from, &si);
    if (!trec || !srec)
        return fail(st, PINAX_ERR_NOT_FOUND, "no such global");
    pnx_global       *t = &st->globals[ti];
    const pnx_global *g = &source->globals[si];
    if (!t->shared)
        return fail(st, PINAX_ERR_STATE, "the script did not declare this global shared");
    const bool index = trec->kind == PNX_G_INDEX;
    if (trec->kind != srec->kind || trec->capacity != srec->capacity ||
        (!index && trec->elem_bytes != srec->elem_bytes) || !text_equal(trec->type, (const char *)srec->type) ||
        (index && ((trec->elem_bytes >> 12) != (srec->elem_bytes >> 12) || t->key_is_str != g->key_is_str ||
                   __builtin_memcmp(st->hash_key, source->hash_key, sizeof st->hash_key) != 0)))
        return fail(st, PINAX_ERR_SIGNATURE,
                    index ? "the index differs: its key, its size or the hash key of the states"
                          : "the two declarations differ in kind, type or size");
    if (g->shared && g->ptr == (const uint8_t *)no_storage)
        return fail(st, PINAX_ERR_STATE, "the source's global is shared and not given itself");
    if (index) { // its slots name rows of the source's table: the target's table must be that one
        const pnx_global *table = &st->globals[t->key & 0xfffu], *from_table = &source->globals[g->key & 0xfffu];
        if (!table->shared || table->ptr != from_table->ptr || table->length != from_table->length)
            return fail(st, PINAX_ERR_STATE, "share the index's table first, from the same state");
    }
    give_shared(st, ti, g->ptr, g->length, g->head, trec->capacity);
    source->frozen = true; // from now on its bytes stay as they are
    return PINAX_OK;
}

// ---- the shareable globals as one file without addresses (RFC-0020 section 4.2) ------------

// The file: this head, one entry per global, then each global's bytes, 16-byte aligned. Nothing in
// it is an address, so every process maps it where it likes.
typedef struct pnx_share_head {
    char          magic[4]; // "PNXS"
    uint32_t      format, order, count;
    uint64_t      length;   // of the whole file
    unsigned char hash_key[16];
    uint8_t       reserved[24];
} pnx_share_head;
typedef struct pnx_share_entry {
    pnx_globalrec rec;           // as the source declared it; reserved: an index's key kind only
    uint32_t      length, table; // cells in use; an index: the entry of its table
    uint64_t      offset, bytes; // from the start of the file
    uint64_t      reserved;      // 0
} pnx_share_entry;
static_assert(sizeof(pnx_share_head) == 64 && sizeof(pnx_share_entry) % 16 == 0, "share file records lose their alignment");

// What a global keeps in its storage, by kind; 0 for a kind that is not shared.
static uint64_t share_bytes(uint32_t kind, uint64_t capacity, uint64_t elem_bytes) {
    switch (kind) {
    case PNX_G_INT: return 8;
    case PNX_G_ARRAY: case PNX_G_LIST: return capacity * elem_bytes;
    case PNX_G_BUFFER: return capacity + 8;
    case PNX_G_TABLE: case PNX_G_ROWS: return capacity * elem_bytes;
    case PNX_G_INDEX: return capacity * 4;
    default: return 0;
    }
}

static bool share_saved(const pinax_state *st, uint32_t k) {
    const pnx_global *g = &st->globals[k];
    if (g->shared || !share_bytes(g->kind, g->capacity, g->elem_bytes))
        return false;
    return g->kind != PNX_G_INDEX || !st->globals[g->key & 0xfffu].shared; // an index goes with its table
}

size_t pinax_share_size(const pinax_state *st) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_READERS)) {
        (void)pnx_refused_in_callback(st);
        return 0;
    }
    if (!st || !st->head)
        return 0;
    uint64_t count = 0, data = 0;
    for (uint32_t k = 0; k < st->head->n_globals; ++k) {
        if (share_saved(st, k)) {
            const pnx_global *g = &st->globals[k];
            ++count;
            data += (share_bytes(g->kind, g->capacity, g->elem_bytes) + 15u) & ~(uint64_t)15u;
        }
    }
    return (size_t)(sizeof(pnx_share_head) + count * sizeof(pnx_share_entry) + data);
}

pinax_err pinax_share_save(const pinax_state *st, pinax_mem out, size_t *written) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !out.ptr || !written)
        return PINAX_ERR_ARGUMENT;
    *written = 0;
    if (!st->head)
        return PINAX_ERR_STATE;
    if (st->host_cur || st->nest || st->loading || st->suspended) // its bytes may be half changed
        return PINAX_ERR_STATE;
    const size_t size = pinax_share_size(st);
    if (out.len < size)
        return PINAX_ERR_NO_ROOM;
    const pnx_globalrec *recs = st->globalrecs;
    uint8_t             *file = out.ptr;
    pnx_share_head       head = {.magic = {'P', 'N', 'X', 'S'}, .format = PINAX_FORMAT, .order = PNX_ORDER_MARK,
                                 .length = size};
    __builtin_memcpy(head.hash_key, st->hash_key, sizeof head.hash_key);
    for (uint32_t k = 0; k < st->head->n_globals; ++k)
        head.count += share_saved(st, k);
    __builtin_memset(file, 0, size);
    __builtin_memcpy(file, &head, sizeof head);
    uint64_t at = sizeof head + (uint64_t)head.count * sizeof(pnx_share_entry);
    uint32_t n = 0;
    for (uint32_t k = 0; k < st->head->n_globals; ++k) {
        if (!share_saved(st, k))
            continue;
        const pnx_global *g = &st->globals[k];
        pnx_share_entry   e = {.rec = recs[k], .length = g->length, .table = UINT32_MAX, .offset = at,
                               .bytes = share_bytes(g->kind, g->capacity, g->elem_bytes)};
        e.rec.reserved = g->kind == PNX_G_INDEX ? recs[k].reserved & 1u : 0;
        for (uint32_t j = 0, m = 0; g->kind == PNX_G_INDEX && j < k; ++j) { // the entry its table got
            if (j == (g->key & 0xfffu))
                e.table = m;
            m += share_saved(st, j);
        }
        __builtin_memcpy(file + sizeof head + (size_t)n * sizeof e, &e, sizeof e);
        __builtin_memcpy(file + at, g->ptr, (size_t)e.bytes);
        at += (e.bytes + 15u) & ~(uint64_t)15u;
        ++n;
    }
    *written = size;
    return PINAX_OK;
}

// The entry `k` of a share file whose head was checked, itself checked: inside the file, aligned,
// of the size its declaration gives, with no more cells in use than it holds.
static const pnx_share_entry *share_entry(pinax_str file, uint32_t k) {
    const pnx_share_head *head = (const pnx_share_head *)(const void *)file.ptr;
    const pnx_share_entry *e = (const pnx_share_entry *)(const void *)(file.ptr + sizeof *head) + k;
    const uint64_t start = sizeof *head + (uint64_t)head->count * sizeof *e;
    const uint64_t want = share_bytes(e->rec.kind, e->rec.capacity, e->rec.elem_bytes);
    if (!terminated(e->rec.name, sizeof e->rec.name) || !terminated(e->rec.type, sizeof e->rec.type) || !want ||
        e->rec.capacity == 0 || e->bytes != want || e->offset % 16 || e->offset < start || e->offset > file.len ||
        e->bytes > file.len - e->offset || e->length > e->rec.capacity || e->reserved)
        return NULL;
    const uint8_t *bytes = file.ptr + e->offset;
    uint64_t       used;
    switch (e->rec.kind) {
    case PNX_G_INT: case PNX_G_ARRAY: case PNX_G_TABLE: // always full
        return e->length == (e->rec.kind == PNX_G_INT ? 1u : e->rec.capacity) ? e : NULL;
    case PNX_G_BUFFER:
        __builtin_memcpy(&used, bytes, 8);
        return used <= e->rec.capacity ? e : NULL;
    case PNX_G_INDEX: { // a power of two of slots, each empty, removed or a row of its table
        if (e->rec.capacity & (e->rec.capacity - 1) || e->table >= k || (e->rec.reserved & ~1u))
            return NULL;
        // the kind first: an index of an index would go on down the file, a call for each entry
        const uint32_t table_kind = ((const pnx_share_entry *)(const void *)(file.ptr + sizeof *head) + e->table)->rec.kind;
        if (table_kind != PNX_G_TABLE && table_kind != PNX_G_ROWS)
            return NULL;
        const pnx_share_entry *table = share_entry(file, e->table);
        if (!table)
            return NULL;
        const uint32_t offset = (e->rec.elem_bytes >> 12) & 0xfffu, extra = e->rec.elem_bytes >> 24;
        if (offset + ((e->rec.reserved & 1u) ? 1u + extra : extra < PNX_W_COUNT ? width_bytes[extra] : UINT32_MAX) >
            table->rec.elem_bytes)
            return NULL;
        for (uint32_t slot = 0; slot < e->rec.capacity; ++slot) {
            uint32_t row;
            __builtin_memcpy(&row, bytes + (size_t)slot * 4, 4);
            if (row != UINT32_MAX && row > table->length) // all ones: a removed entry
                return NULL;
        }
        return e;
    }
    default: return e;
    }
}

pinax_err pinax_share_file(pinax_state *st, const char *global, pinax_str file, const char *from) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !global || !from || !file.ptr)
        return PINAX_ERR_ARGUMENT;
    if (!st->head)
        return fail(st, PINAX_ERR_STATE, "no code loaded");
    if (run_unfinished(st))
        return fail(st, PINAX_ERR_STATE, "a run of the state is not finished");
    if ((uintptr_t)file.ptr % 16)
        return fail(st, PINAX_ERR_ARGUMENT, "the file's bytes must start 16-byte aligned (a mapping always does)");
    pnx_share_head head;
    if (file.len < sizeof head)
        return fail(st, PINAX_ERR_FORMAT, "not a share file");
    __builtin_memcpy(&head, file.ptr, sizeof head);
    if (__builtin_memcmp(head.magic, "PNXS", 4) != 0 || head.format != PINAX_FORMAT || head.order != PNX_ORDER_MARK ||
        head.length != file.len || head.count > (file.len - sizeof head) / sizeof(pnx_share_entry))
        return fail(st, PINAX_ERR_FORMAT, "not a share file of this format and byte order, or cut short");
    uint32_t             ti = UINT32_MAX, fi = UINT32_MAX;
    const pnx_globalrec *trec = global_rec(st, global, &ti);
    const pnx_share_entry *entries = (const pnx_share_entry *)(const void *)(file.ptr + sizeof head);
    for (uint32_t k = 0; fi == UINT32_MAX && k < head.count; ++k) {
        if (terminated(entries[k].rec.name, sizeof entries[k].rec.name) && text_equal(entries[k].rec.name, from))
            fi = k;
    }
    if (!trec || fi == UINT32_MAX)
        return fail(st, PINAX_ERR_NOT_FOUND, "no such global");
    const pnx_share_entry *e = share_entry(file, fi);
    if (!e)
        return fail(st, PINAX_ERR_FORMAT, "the file's entry for this global is damaged");
    pnx_global *t = &st->globals[ti];
    if (!t->shared)
        return fail(st, PINAX_ERR_STATE, "the script did not declare this global shared");
    const bool index = trec->kind == PNX_G_INDEX;
    if (trec->kind != e->rec.kind || trec->capacity != e->rec.capacity ||
        (!index && trec->elem_bytes != e->rec.elem_bytes) || !text_equal(trec->type, e->rec.type) ||
        (index && ((trec->elem_bytes >> 12) != (e->rec.elem_bytes >> 12) || t->key_is_str != (e->rec.reserved & 1u) ||
                   __builtin_memcmp(st->hash_key, head.hash_key, sizeof st->hash_key) != 0)))
        return fail(st, PINAX_ERR_SIGNATURE,
                    index ? "the index differs: its key, its size or the hash key of the state and the file"
                          : "the two declarations differ in kind, type or size");
    if (index) { // its slots name rows of the file's table: the state's table must be that one
        const pnx_share_entry *table = &entries[e->table];
        const pnx_global      *mine = &st->globals[t->key & 0xfffu];
        if (!mine->shared || mine->ptr != file.ptr + table->offset || mine->length != table->length)
            return fail(st, PINAX_ERR_STATE, "share the index's table first, from the same file");
    }
    give_shared(st, ti, (uint8_t *)(uintptr_t)(file.ptr + e->offset), e->length, 0, trec->capacity);
    return PINAX_OK;
}

// ---- declared in pinax.h, not in P0 ---------------------------------------------------------

pinax_token pinax_call_pending(pinax_call *call) {
    pinax_state *st = call->state;
    if (!call->token)
        call->token = ++st->token_serial;
    return call->token;
}

// Puts the results of a host operation where the call that started it expected them. `region`
// is the top of the region of the run that waits; strings are copied there.
static pinax_err wake(pinax_state *st, const pnx_wait *w, int64_t *ibank, pnx_scell *sbank, uint32_t *region_used,
                      uint32_t region_len, const pinax_args *results) {
    const pnx_counts n = w->host->counts;
    if ((n.int_results && !(results && results->ri)) || (n.str_results && !(results && results->rs)))
        return PINAX_ERR_ARGUMENT;
    for (uint32_t k = 0; k < n.int_results; ++k) {
        if (k < PNX_HOST_WIDTHS && !pnx_width_holds(results->ri[k], w->host->res_width[k])) // RFC-0025
            return PINAX_ERR_OVERFLOW;
        ibank[w->ia + n.int_args + k] = results->ri[k];
    }
    for (uint32_t k = 0; k < n.str_results; ++k) {
        const pinax_str s = results->rs[k];
        if (s.len > region_len - *region_used)
            return PINAX_ERR_FULL;
        if (s.len)
            __builtin_memcpy(st->region + *region_used, s.ptr, s.len);
        sbank[w->sa + n.str_args + k] = (pnx_scell){s.len ? PNX_SEG_REGION : PNX_SEG_EMPTY, (uint32_t)s.len,
                                                    s.len ? *region_used : 0};
        *region_used += (uint32_t)s.len;
    }
    return PINAX_OK;
}

pinax_err pinax_complete(pinax_state *st, pinax_token token, pinax_err outcome, const pinax_args *results) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !token)
        return PINAX_ERR_ARGUMENT;
    if (st->host_cur)
        return fail(st, PINAX_ERR_STATE, "a host word is running");
    if (st->main_wait.token == token) { // the main run waits
        const pnx_wait w = st->main_wait;
        if (outcome == PINAX_OK)
            outcome = wake(st, &w, st->ibank, st->sbank, &st->region_used, st->region_len, results);
        st->main_wait.token = 0;
        if (outcome == PINAX_OK)
            st->pc += w.fails ? 1u : 0u; // past the failure word
        else if (w.fails && outcome >= PINAX_ERR_FAILED) {
            PNX_FAIL_BEGINS(st);
            st->fail = outcome;
        } else
            st->main_fault = outcome >= PINAX_ERR_FAILED ? outcome : PINAX_ERR_STATE;
        return PINAX_OK;
    }
    for (uint32_t k = 0; st->head && k < st->head->n_globals; ++k) {
        const pnx_global *g = &st->globals[k];
        for (uint32_t slot = 0; g->kind == PNX_G_TASKS && slot < g->capacity; ++slot) {
            pnx_task *t = (pnx_task *)(void *)g->ptr + slot;
            if (t->state != PNX_TASK_WAITING || t->wait.token != token)
                continue;
            if (outcome == PINAX_OK)
                outcome = wake(st, &t->wait, t->ibank, t->sbank, &t->ctx.region_used, t->ctx.region_len, results);
            if (t->cancelled && t->wait.fails) // cancelled while it waited: that is what it learns
                outcome = PINAX_ERR_CANCELLED;
            t->wait.token = 0;
            t->state = PNX_TASK_READY;
            if (outcome == PINAX_OK)
                t->ctx.pc += t->wait.fails ? 1u : 0u;
            else if (t->wait.fails && outcome >= PINAX_ERR_FAILED)
                t->wake_fail = outcome;
            else
                t->wake_fault = outcome >= PINAX_ERR_FAILED ? outcome : PINAX_ERR_STATE;
            return PINAX_OK;
        }
    }
    return fail(st, PINAX_ERR_NOT_FOUND, "no run waits for this operation");
}

void pinax_set_resolver(pinax_state *st, pinax_resolve_fn resolve, void *user) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0)) {
        (void)pnx_refused_in_callback(st);
        return;
    }
    if (st) {
        st->resolve = resolve;
        st->resolve_user = user;
        if (st->typed_only) { // a typed resolver was set: no falling back to one that cannot be checked
            (void)fail(st, PINAX_ERR_STATE, "pinax_set_resolver: this state has a typed resolver");
            return;
        }
        for (uint32_t k = 0; st->from_image && resolve && k < st->n_hosts; ++k) { // the externs of an image
            pnx_host *h = &st->hosts[k];
            if (h->module[0] == '@' && !h->ext)
                PNX_CALL_OUT(st, PNX_CB_RESOLVER,
                             h->ext = resolve(user, (pinax_str){(const unsigned char *)h->module + 1, __builtin_strlen(h->module) - 1},
                                              (pinax_str){(const unsigned char *)h->name, __builtin_strlen(h->name)}));
        }
    }
}

// The kind of one parameter of an extern signature, from its words: [name] [owned] type.
static bool extern_kind(const pinax_state *st, const char *type, size_t len, bool owned, bool result, uint8_t *kind) {
    for (uint32_t k = 0; k < st->n_handle_types; ++k) {
        if (token_is(type, len, st->handle_types[k].name)) {
            *kind = (uint8_t)(PNX_XA_HANDLE + k + (owned && !result ? PNX_XA_OWNED : 0));
            return true;
        }
    }
    if (owned || token_is(type, len, "float"))
        return false;
    const bool text = token_is(type, len, "str"), ctext = token_is(type, len, "cstr");
    if ((text || ctext) && result)
        return false;
    *kind = text ? PNX_XA_STR : ctext ? PNX_XA_CSTR : PNX_XA_INT;
    return true;
}

// Reads "(a int, s str gives r file or fail)" into the layout of the C call.
static bool extern_layout(const pinax_state *st, const char *sig, pnx_host *h) {
    const char *p = sig;
    if (*p++ != '(')
        return false;
    bool results = false, owned = false, fails = false;
    unsigned tokens = 0, c_args = 0;
    const char *type = NULL;
    size_t type_len = 0;
    h->ext_n = 0;
    h->ext_result = PNX_XA_NONE;
    for (;;) {
        while (*p == ' ')
            ++p;
        const char *start = p;
        while (is_name_char(*p))
            ++p;
        const size_t len = (size_t)(p - start);
        const bool is_gives = len && token_is(start, len, "gives"), is_or = len && token_is(start, len, "or");
        if (len && !is_gives && !is_or) {
            if (token_is(start, len, "owned"))
                owned = true;
            type = start;
            type_len = len;
            if (!sig_base(&p, &type, &type_len))
                return false;
            ++tokens;
            continue;
        }
        if (tokens) {
            uint8_t kind;
            if (!extern_kind(st, type, type_len, owned, results, &kind))
                return false;
            if (results) {
                if (h->ext_result != PNX_XA_NONE)
                    return false; // one result
                h->ext_result = kind;
            } else {
                c_args += kind == PNX_XA_STR ? 2 : 1;
                if (h->ext_n == 8 || c_args > 8)
                    return false;
                h->ext_kind[h->ext_n++] = kind;
            }
            tokens = 0;
            owned = false;
        }
        if (is_gives) {
            results = true;
        } else if (is_or) {
            fails = true; // "or fail)": the shape was checked by pnx_signature_counts
            while (*p && *p != ')')
                ++p;
        } else if (*p == ',') {
            ++p;
        }
        if (*p == ')')
            break;
        if (!*p)
            return false;
    }
    // only a pointer can say that the call failed: by being null
    return !fails || h->ext_result >= PNX_XA_HANDLE;
}

typedef intptr_t x0(void);
typedef intptr_t x1(intptr_t);
typedef intptr_t x2(intptr_t, intptr_t);
typedef intptr_t x3(intptr_t, intptr_t, intptr_t);
typedef intptr_t x4(intptr_t, intptr_t, intptr_t, intptr_t);
typedef intptr_t x5(intptr_t, intptr_t, intptr_t, intptr_t, intptr_t);
typedef intptr_t x6(intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t);
typedef intptr_t x7(intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t);
typedef intptr_t x8(intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t);

// The host word behind every extern: lays the arguments out as RFC-0015 section 4.3 says and
// calls the C function.
static pinax_err extern_call(pinax_call *call, void *user, const pinax_args *args) {
    const pnx_host *h = user;
    pinax_state *st = call->state;
    const uint32_t region_mark = st->region_used;
    intptr_t a[8] = {0};
    pinax_handle taken[8];
    uint8_t taken_type[8];
    unsigned n = 0, ni = 0, ns = 0, n_taken = 0;
    for (unsigned k = 0; k < h->ext_n; ++k) {
        const uint8_t kind = h->ext_kind[k];
        if (kind == PNX_XA_INT) {
            a[n++] = (intptr_t)args->i[ni++];
        } else if (kind == PNX_XA_STR) {
            a[n++] = (intptr_t)args->s[ns].ptr;
            a[n++] = (intptr_t)args->s[ns++].len;
        } else if (kind == PNX_XA_CSTR) { // a copy with a NUL after it, for the time of the call
            const pinax_str s = args->s[ns++];
            uint8_t *copy = pnx_region_alloc(st, s.len + 1);
            if (!copy) {
                pnx_region_give_back(st, region_mark);
                return PINAX_ERR_FULL;
            }
            if (s.len)
                __builtin_memcpy(copy, s.ptr, s.len);
            copy[s.len] = 0;
            a[n++] = (intptr_t)copy;
        } else {
            const uint32_t type = (uint32_t)(kind & 0x0fu) + 1;
            const pinax_handle handle = (pinax_handle)args->i[ni++];
            void *object = pinax_handle_get(st, type, handle);
            if (!object) {
                pnx_region_give_back(st, region_mark);
                return PINAX_ERR_STALE;
            }
            if (kind & PNX_XA_OWNED) {
                taken[n_taken] = handle;
                taken_type[n_taken++] = (uint8_t)type;
            }
            a[n++] = (intptr_t)object;
        }
    }
    intptr_t r = 0;
    switch (n) {
    case 0: r = ((x0 *)h->ext)(); break;
    case 1: r = ((x1 *)h->ext)(a[0]); break;
    case 2: r = ((x2 *)h->ext)(a[0], a[1]); break;
    case 3: r = ((x3 *)h->ext)(a[0], a[1], a[2]); break;
    case 4: r = ((x4 *)h->ext)(a[0], a[1], a[2], a[3]); break;
    case 5: r = ((x5 *)h->ext)(a[0], a[1], a[2], a[3], a[4]); break;
    case 6: r = ((x6 *)h->ext)(a[0], a[1], a[2], a[3], a[4], a[5]); break;
    case 7: r = ((x7 *)h->ext)(a[0], a[1], a[2], a[3], a[4], a[5], a[6]); break;
    default: r = ((x8 *)h->ext)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]); break;
    }
    pnx_region_give_back(st, region_mark);
    for (unsigned k = 0; k < n_taken; ++k) // the function took the object: the script's handle ends
        (void)pinax_handle_release(st, taken_type[k], taken[k]);
    if (h->ext_result == PNX_XA_INT) {
        args->ri[0] = (int64_t)r;
    } else if (h->ext_result >= PNX_XA_HANDLE) {
        pinax_handle out;
        if (!r)
            return PINAX_ERR_FAILED;
        const pinax_err err = pinax_handle_new(st, (uint32_t)(h->ext_result & 0x0fu) + 1, (void *)r, &out);
        if (err != PINAX_OK)
            return err;
        args->ri[0] = (int64_t)out;
    }
    return PINAX_OK;
}

// The C layout of an extern as the declaration makes it, in the terms of pinax_c_layout.
static void layout_of(const pinax_state *st, const pnx_host *h, pinax_c_layout *l) {
    *l = (pinax_c_layout){.struct_size = sizeof *l, .n_args = h->ext_n};
    for (uint32_t k = 0; k < h->ext_n; ++k) {
        const uint8_t x = h->ext_kind[k];
        if (x >= PNX_XA_HANDLE) {
            const bool owned = x >= PNX_XA_HANDLE + PNX_XA_OWNED;
            l->arg[k] = owned ? PINAX_C_OWNED : PINAX_C_HANDLE;
            l->arg_type[k] = st->handle_types[x - PNX_XA_HANDLE - (owned ? PNX_XA_OWNED : 0)].name;
        } else {
            l->arg[k] = x == PNX_XA_STR ? PINAX_C_STR : x == PNX_XA_CSTR ? PINAX_C_CSTR : PINAX_C_INT;
        }
    }
    if (h->ext_result >= PNX_XA_HANDLE) {
        l->result = PINAX_C_HANDLE;
        l->result_type = st->handle_types[h->ext_result - PNX_XA_HANDLE].name;
    } else {
        l->result = h->ext_result == PNX_XA_INT ? PINAX_C_INT : PINAX_C_NONE;
    }
    l->fails = 0;
    for (const char *p = h->signature; *p; ++p)
        if (p[0] == ' ' && p[1] == 'o' && p[2] == 'r' && p[3] == ' ' && p[4] == 'f') // " or fail"
            l->fails = 1;
}

static bool same_type_name(const char *a, const char *b) {
    return a && b && text_equal(a, b);
}

// Text of a layout, for the error: "(int, str, handle file gives int or fail)". Appends to out at *n.
static void layout_put(char *out, size_t cap, size_t *n, const char *text) {
    while (*text && *n + 1 < cap)
        out[(*n)++] = *text++;
    out[*n < cap ? *n : cap - 1] = '\0';
}
static void layout_text(const pinax_c_layout *l, char *out, size_t cap, size_t *n) {
    static const char *const kind[] = {"none", "int", "str", "cstr", "handle", "owned"};
    layout_put(out, cap, n, "(");
    for (uint32_t k = 0; k < l->n_args && k < 8; ++k) {
        if (k)
            layout_put(out, cap, n, ", ");
        layout_put(out, cap, n, l->arg[k] <= 5 ? kind[l->arg[k]] : "?");
        if (l->arg[k] >= PINAX_C_HANDLE && l->arg[k] <= 5) {
            layout_put(out, cap, n, " ");
            layout_put(out, cap, n, l->arg_type[k] ? l->arg_type[k] : "?");
        }
    }
    if (l->result != PINAX_C_NONE) {
        layout_put(out, cap, n, l->n_args ? " gives " : "gives ");
        layout_put(out, cap, n, l->result <= 5 ? kind[l->result] : "?");
        if (l->result == PINAX_C_HANDLE) {
            layout_put(out, cap, n, " ");
            layout_put(out, cap, n, l->result_type ? l->result_type : "?");
        }
    }
    layout_put(out, cap, n, l->fails ? " or fail)" : ")");
}

// Asks the typed resolver for the function of `h` and compares the layout it describes with the declaration's.
static pinax_err typed_link(pinax_state *st, pnx_host *h) {
    pinax_c_layout want, got = {.struct_size = sizeof got};
    layout_of(st, h, &want);
    const pinax_str library = {(const unsigned char *)h->module + 1, __builtin_strlen(h->module) - 1};
    const pinax_str symbol = {(const unsigned char *)h->name, __builtin_strlen(h->name)};
    pinax_extern_fn fn = NULL;
    PNX_CALL_OUT(st, PNX_CB_RESOLVER, fn = st->typed_resolve(st->typed_user, library, symbol, &got));
    if (!fn) {
        h->ext = NULL;
        return PINAX_OK; // the caller says "the host does not give this function"
    }
    bool same = got.n_args == want.n_args && got.result == want.result && got.fails == want.fails &&
                (want.result != PINAX_C_HANDLE || same_type_name(got.result_type, want.result_type));
    for (uint32_t k = 0; same && k < want.n_args; ++k)
        same = got.arg[k] == want.arg[k] && (want.arg[k] < PINAX_C_HANDLE || same_type_name(got.arg_type[k], want.arg_type[k]));
    if (!same) {
        char *const text = st->layout_error;
        const size_t cap = sizeof st->layout_error;
        size_t n = 0;
        layout_put(text, cap, &n, "extern ");
        layout_put(text, cap, &n, h->name);
        layout_put(text, cap, &n, ": the host describes it ");
        layout_text(&got, text, cap, &n);
        layout_put(text, cap, &n, ", the script declares ");
        layout_text(&want, text, cap, &n);
        h->ext = NULL;
        return fail(st, PINAX_ERR_SIGNATURE, text);
    }
    h->ext = fn;
    return PINAX_OK;
}

pinax_err pinax_set_typed_resolver(pinax_state *st, pinax_typed_resolve_fn resolve, void *user) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !resolve)
        return PINAX_ERR_ARGUMENT;
    st->typed_resolve = resolve;
    st->typed_user = user;
    st->typed_only = true;
    pinax_err first = PINAX_OK;
    // every extern there is, checked now: those of an image, and those an untyped resolver linked before
    for (uint32_t k = 0; k < st->n_hosts; ++k) {
        pnx_host *h = &st->hosts[k];
        if (h->module[0] == '@' && (h->ext || st->from_image)) {
            const pinax_err err = typed_link(st, h);
            if (err != PINAX_OK && first == PINAX_OK)
                first = err;
        }
    }
    return first;
}

pinax_err pnx_extern_link(pinax_state *st, const char *module, const char *name, const char *signature,
                          uint32_t *index) {
    pnx_host made = {0};
    if (!copy_text(made.module, sizeof made.module, module) || !copy_text(made.name, sizeof made.name, name) ||
        !copy_text(made.signature, sizeof made.signature, signature))
        return fail(st, PINAX_ERR_ARGUMENT, "extern: the library or function name is too long");
    if (!pnx_signature_counts(made.signature, &made.counts) || !extern_layout(st, made.signature, &made) ||
        !host_widths(&made))
        return fail(st, PINAX_ERR_TYPE,
                    "extern: int, handle, str and cstr arguments (eight for C at most), one int or handle result; "
                    "or fail only with a handle result");
    for (uint32_t k = 0; k < st->n_hosts; ++k) {
        if (text_equal(st->hosts[k].module, module) && text_equal(st->hosts[k].name, name)) {
            if (!text_equal(st->hosts[k].signature, signature))
                return fail(st, PINAX_ERR_SIGNATURE, "extern: the function is already declared with another signature");
            *index = k;
            return PINAX_OK;
        }
    }
    if (st->n_hosts == st->host_slots)
        return fail(st, PINAX_ERR_NO_ROOM, "too many host words and extern functions: give the state more host_slots");
    if (!st->resolve && !st->typed_resolve)
        return fail(st, PINAX_ERR_NOT_FOUND, "extern: the host gave no resolver, so no C function can be named");
    if (st->typed_resolve) {
        const pinax_err err = typed_link(st, &made);
        if (err != PINAX_OK)
            return err;
    } else {
        const pinax_str library = {(const unsigned char *)module + 1, __builtin_strlen(module) - 1};
        const pinax_str symbol = {(const unsigned char *)name, __builtin_strlen(name)};
        PNX_CALL_OUT(st, PNX_CB_RESOLVER, made.ext = st->resolve(st->resolve_user, library, symbol));
    }
    if (!made.ext)
        return fail(st, PINAX_ERR_NOT_FOUND, "extern: the host does not give this function");
    pnx_host *h = &st->hosts[st->n_hosts];
    *h = made;
    h->fn = extern_call;
    h->user = h;
    *index = st->n_hosts++;
    return PINAX_OK;
}

pinax_err pinax_handle_type(pinax_state *st, const char *name, void (*close)(void *object, void *user),
                            void *user, uint32_t *out_type) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !name || !out_type)
        return PINAX_ERR_ARGUMENT;
    for (uint32_t k = 0; st->from_image && k < st->n_handle_types; ++k) { // given again: its number back
        if (text_equal(st->handle_types[k].name, name)) {
            st->handle_types[k].close = close;
            st->handle_types[k].user = user;
            *out_type = k + 1;
            return PINAX_OK;
        }
    }
    if (st->head)
        return fail(st, PINAX_ERR_STATE, "handle types must be given before code is loaded");
    if (st->n_handle_types == PNX_MAX_HANDLE_TYPES)
        return fail(st, PINAX_ERR_NO_ROOM, "too many handle types");
    for (uint32_t k = 0; k < st->n_handle_types; ++k) {
        if (text_equal(st->handle_types[k].name, name) && st->handle_types[k].close == close &&
            st->handle_types[k].user == user) { // the same type given again (two modules share it): its number
            *out_type = k + 1;
            return PINAX_OK;
        }
        if (text_equal(st->handle_types[k].name, name))
            return fail(st, PINAX_ERR_ARGUMENT, "a handle type of this name exists");
    }
    pnx_handle_type *type = &st->handle_types[st->n_handle_types];
    if (!copy_text(type->name, sizeof type->name, name))
        return fail(st, PINAX_ERR_ARGUMENT, "handle type: the name is too long");
    type->close = close;
    type->user = user;
    *out_type = ++st->n_handle_types;
    return PINAX_OK;
}

// The slot a handle of this type names, or NULL when it is stale or of another type.
static pnx_handle_slot *handle_slot(pinax_state *st, uint32_t type, pinax_handle handle) {
    const uint32_t slot = (uint32_t)handle - 1;
    if (!st || type == 0 || slot >= st->handle_slots)
        return NULL;
    pnx_handle_slot *h = &st->handles[slot];
    return h->type == type && h->generation == (uint32_t)(handle >> 32) ? h : NULL;
}

pinax_err pinax_handle_new(pinax_state *st, uint32_t type, void *object, pinax_handle *out) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_BIT(PNX_CB_HOST)))
        return pnx_refused_in_callback(st);
    if (!st || !out || type == 0 || type > st->n_handle_types)
        return PINAX_ERR_ARGUMENT;
    if (st->handle_free == 0)
        return fail(st, PINAX_ERR_FULL, "the handle table is full (config.handle_slots)");
    const uint32_t slot = st->handle_free - 1;
    pnx_handle_slot *h = &st->handles[slot];
    st->handle_free = h->next_free;
    ++h->generation; // odd: in use
    h->object = object;
    h->type = type;
    h->run = st->run_serial;
    if (++st->handles_open > st->handles_peak)
        st->handles_peak = st->handles_open;
    *out = (uint64_t)h->generation << 32 | (slot + 1u);
    return PINAX_OK;
}

void *pinax_handle_get(pinax_state *st, uint32_t type, pinax_handle handle) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_BIT(PNX_CB_HOST) | PNX_CB_BIT(PNX_CB_CLOSE))) {
        (void)pnx_refused_in_callback(st);
        return NULL;
    }
    const pnx_handle_slot *h = handle_slot(st, type, handle);
    return h ? h->object : NULL;
}

// The host took the object back (it closes it itself); the handle is dead from now on.
pinax_err pinax_handle_release(pinax_state *st, uint32_t type, pinax_handle handle) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_BIT(PNX_CB_HOST) | PNX_CB_BIT(PNX_CB_CLOSE)))
        return pnx_refused_in_callback(st);
    pnx_handle_slot *h = handle_slot(st, type, handle);
    if (!h)
        return st ? fail(st, PINAX_ERR_STALE, "the handle is not open") : PINAX_ERR_ARGUMENT;
    handle_drop(st, (uint32_t)(h - st->handles), false);
    return PINAX_OK;
}

pinax_err pinax_global_find(pinax_state *st, const char *name, pinax_global *out) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_BIT(PNX_CB_HOST)))
        return pnx_refused_in_callback(st);
    if (!st || !name || !out)
        return PINAX_ERR_ARGUMENT;
    if (!st->head)
        return fail(st, PINAX_ERR_STATE, "no code loaded");
    const pnx_globalrec *recs = st->globalrecs;
    for (uint32_t k = 0; k < st->head->n_globals; ++k) {
        if (!text_equal(recs[k].name, name))
            continue;
        const pnx_global *g = &st->globals[k];
        if (g->kind == PNX_G_INDEX)
            break; // an index is not data of its own
        const bool buffer = g->kind == PNX_G_BUFFER;
        out->ptr = buffer ? g->ptr + 8 : g->ptr; // a buffer's bytes follow its 64-bit length
        out->element_bytes = buffer ? 1 : g->elem_bytes;
        out->capacity = g->capacity;
        out->type.ptr = (const unsigned char *)recs[k].type;
        out->type.len = __builtin_strlen(recs[k].type);
        out->number = k;
        return PINAX_OK;
    }
    return fail(st, PINAX_ERR_NOT_FOUND, "no such global");
}


// ---- images and clones (D0036) ------------------------------------------------------------
//
// An image is a head and the used part of the block, byte for byte. Everything in the block
// that names a place in it is an address; opening moves those addresses to where the block is
// now. What belongs to the process that saved it (host functions and their data, handle
// objects, bound memory, the static texts) is let go, and the host gives it again by name.

typedef struct pnx_image_head {
    uint8_t  magic[4]; // "PNXI"
    uint16_t format;   // PINAX_FORMAT
    uint16_t order;    // PNX_ORDER_MARK as the saving machine wrote it
    uint32_t head_bytes, reserved;
    uint64_t layout;    // image_layout() of the build that saved it
    uint64_t used;      // the bytes of the block that follow
    uint64_t base;      // where the block began when it was saved
    uint64_t block_len; // how long that block was
    uint8_t  spare[16];
} pnx_image_head;
static_assert(sizeof(pnx_image_head) == 64, "the head of an image keeps the state 16-byte aligned");

// FNV-1a over the sizes and a few places of what the block holds, and the numbers its code
// and texts depend on: a build that differs in any of them refuses the image. The standard modules
// the build holds are among them (D0122): an image is not checked instruction by instruction as a
// container is, so a build without json must not open one whose code may call it.
static uint64_t image_layout(uint32_t container) {
    uint64_t built = 0;
    for (uint32_t m = 7; m <= 12; ++m)
        built |= (uint64_t)pnx_module_built(m) << m;
    const uint64_t parts[] = {sizeof(pinax_state), sizeof(pnx_task), sizeof(pnx_global), sizeof(pnx_host),
                              sizeof(pnx_handle_slot), sizeof(pnx_handle_type), sizeof(pnx_context),
                              sizeof(pnx_scell), sizeof(pnx_frame), sizeof(pnx_counts), sizeof(void *),
                              offsetof(pinax_state, symbols), sizeof(pnx_symbols), offsetof(pinax_state, handles),
                              offsetof(pinax_state, counts),
                              offsetof(pinax_state, globals), offsetof(pinax_state, main), offsetof(pnx_task, ctx),
                              offsetof(pnx_global, own), offsetof(pnx_global, shared), offsetof(pnx_host, fn), PNX_OP_COUNT, container,
                              PINAX_FORMAT, pnx_static_len, PNX_SEG_COUNT, PNX_MAX_STORES, PNX_MAX_HANDLE_TYPES, built};
    uint64_t hash = 0xcbf29ce484222325u;
    for (size_t k = 0; k < sizeof parts / sizeof parts[0]; ++k)
        hash = (hash ^ parts[k]) * 0x100000001b3u;
    return pnx_symbols_layout(hash);
}

// ---- exported code (RFC-0028) -------------------------------------------------------------

uint64_t pnx_native_hash(const pinax_state *st, uint32_t n_code, uint32_t n_words) {
    uint64_t hash = image_layout(PNX_CONTAINER_VERSION);
#if defined(PINAX_BUDGET_EACH)
    hash = (hash ^ 0x45414348u) * 0x100000001b3u; // a build that charges every instruction counts otherwise
#endif
#if defined(PINAX_CHECK_PROOFS)
    hash = (hash ^ 0x50524f46u) * 0x100000001b3u;
#endif
    hash = (hash ^ n_code) * 0x100000001b3u;
    for (uint32_t k = 0; k < n_code; ++k)
        hash = (hash ^ st->code[k]) * 0x100000001b3u;
    hash = (hash ^ n_words) * 0x100000001b3u;
    for (uint32_t k = 0; k < n_words; ++k)
        hash = (hash ^ ((uint64_t)st->words[k].entry << 32 | st->words[k].length)) * 0x100000001b3u;
    return hash;
}

// Checked again when the program's length changed since: a load only appends (its code after the code
// there is, its words after the words), a load undone gives back exactly what it took, and `redefine`,
// the one change to an earlier word, appends the new body. So the same lengths are the same program.
static void native_check(pinax_state *st) {
    const uint32_t n_code = st->head ? st->head->n_code : 0, n_words = st->head ? st->head->n_words : 0;
    if (st->native_code == n_code && st->native_words == n_words)
        return;
    st->native_code = n_code;
    st->native_words = n_words;
    const pinax_native *t = st->native;
    const uint32_t code_words = t->code_words ? t->code_words : n_code, words = t->code_words ? t->words : n_words;
    st->native_bound = code_words <= n_code && words <= n_words && pnx_native_hash(st, code_words, words) == t->hash;
    st->native_prefix = st->native_bound ? code_words : 0;
}

static void native_forget(pinax_state *st) {
    st->native_bound = false;
    st->native_code = st->native_words = UINT32_MAX; // checked at the next run
    st->native_prefix = 0;
}

pinax_err pnx_run_code(pinax_state *st) {
    if (st->native) {
        native_check(st);
        if (st->native_bound) {
            ++st->native_runs;
            pinax_err err;
            do // a task of an `apart` set that faulted ended alone: on from where the state stands
                err = st->native->run(st);
            while (err == PNX_STEP_ON);
            return err;
        }
    }
    return pnx_execute(st);
}

#if !defined(PINAX_NO_NATIVE) // exported code only
pinax_err pnx_leave_native(pinax_state *st) {
    ++st->native_leaves;
    return pnx_execute_prefix(st);
}
#endif

pinax_err pinax_native_attach(pinax_state *st, const pinax_native *native) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || (native && (native->struct_size != sizeof *native || !native->run || (native->code_words == 0) != (native->words == 0))))
        return PINAX_ERR_ARGUMENT;
#if defined(PINAX_NO_NATIVE) // the bodies exported code needs are not built (pinax_vm.c)
    if (native)
        return fail(st, PINAX_ERR_ARGUMENT, "exported code is not in this build of the library");
#endif
    if (st->suspended || st->host_cur || st->loading)
        return fail(st, PINAX_ERR_STATE, "a run is not finished");
    st->native = native;
    native_forget(st);
    return PINAX_OK;
}

size_t pinax_image_size(const pinax_state *st) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_READERS)) {
        (void)pnx_refused_in_callback(st);
        return 0;
    }
    return st ? sizeof(pnx_image_head) + st->used : 0;
}

pinax_err pinax_image_save(const pinax_state *st, pinax_mem out, size_t *written) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    if (!st || !out.ptr || !written)
        return PINAX_ERR_ARGUMENT;
    *written = 0;
    if (st->host_cur || st->nest || st->loading) // a host word runs, or a load is not finished
        return PINAX_ERR_STATE;
    const size_t size = pinax_image_size(st);
    if (out.len < size)
        return PINAX_ERR_NO_ROOM;
    const pnx_image_head head = {.magic = {'P', 'N', 'X', 'I'}, .format = PINAX_FORMAT, .order = PNX_ORDER_MARK,
                                 .head_bytes = sizeof head, .layout = image_layout(PNX_CONTAINER_VERSION), .used = st->used,
                                 .base = (uint64_t)(uintptr_t)st->block, .block_len = st->block_len};
    __builtin_memcpy(out.ptr, &head, sizeof head);
    __builtin_memmove((uint8_t *)out.ptr + sizeof head, st->block, st->used);
    *written = size;
    return PINAX_OK;
}

// Addresses of the block as it was saved, from `lo` to `hi` (its end included), move by `by`.
// An address outside it is no address an image may hold: `bad` is set.
typedef struct moving {
    uintptr_t lo, hi;
    ptrdiff_t by;
    bool      bad;
} moving;

static void *moved(moving *m, const void *p) {
    const uintptr_t a = (uintptr_t)p;
    if (!p)
        return NULL;
    if (a < m->lo || a > m->hi) {
        m->bad = true;
        return NULL;
    }
    return (void *)(a + (uintptr_t)m->by);
}
#define MOVE(field) ((field) = (typeof(field))moved(&m, (const void *)(field)))

static void *image_moved(void *user, const void *p) {
    return moved(user, p);
}

// A string value whose bytes are not in the block as it is now (a host's text, bound memory,
// anything an image cannot carry) becomes empty.
static void scrub_cells(pinax_state *st, pnx_scell *cells, uint32_t count) {
    const uintptr_t lo = (uintptr_t)st->block, hi = lo + st->used;
    for (uint32_t k = 0; cells && k < count; ++k) {
        pnx_scell *c = &cells[k];
        bool keep = c->segment == PNX_SEG_EMPTY || c->segment == PNX_SEG_DONE ? c->length == 0
                  : c->segment == PNX_SEG_STATIC ? c->offset <= pnx_static_len && c->length <= pnx_static_len - c->offset
                                                 : false;
        if (c->segment == PNX_SEG_CONST || c->segment == PNX_SEG_GLOBAL || c->segment == PNX_SEG_REGION) {
            const uintptr_t at = (uintptr_t)st->segment[c->segment] + (uintptr_t)c->offset;
            keep = c->offset < UINTPTR_MAX / 2 && at >= lo && at <= hi && c->length <= hi - at;
        }
        if (!keep)
            *c = (pnx_scell){PNX_SEG_EMPTY, 0, 0};
    }
}

pinax_err pinax_image_open(pinax_mem block, pinax_str image, const pinax_config *config, pinax_state **out) {
    if (!out)
        return PINAX_ERR_ARGUMENT;
    *out = NULL;
    if (!block.ptr || !image.ptr || !config_known(config))
        return PINAX_ERR_ARGUMENT;
    pnx_image_head head;
    if (image.len < sizeof head)
        return PINAX_ERR_FORMAT;
    __builtin_memcpy(&head, image.ptr, sizeof head);
    if (__builtin_memcmp(head.magic, "PNXI", 4) != 0 || head.format != PINAX_FORMAT || head.order != PNX_ORDER_MARK ||
        head.head_bytes != sizeof head || // an image of container 8 (0.42.0, 0.43.0) opens too: its code chose no pool or index
        (head.layout != image_layout(PNX_CONTAINER_VERSION) && head.layout != image_layout(8)) || head.used < sizeof(pinax_state) ||
        head.used > image.len - sizeof head || image.len - sizeof head != head.used)
        return PINAX_ERR_FORMAT;
    const size_t used = (size_t)head.used;
    uint8_t     *body = (uint8_t *)block.ptr + sizeof head;
    const size_t skip = (size_t)(-(uintptr_t)body & 15u);
    if (block.len < sizeof head + skip + used)
        return PINAX_ERR_NO_ROOM;
    if ((const void *)image.ptr == block.ptr) { // in place: only when the block is not 16-byte aligned are bytes moved
        if (skip)
            __builtin_memmove(body + skip, body, used);
    } else {
        __builtin_memcpy(block.ptr, &head, sizeof head);
        __builtin_memmove(body + skip, image.ptr + sizeof head, used);
    }
    body += skip;
    pinax_state *st = (pinax_state *)(void *)body;
    moving       m = {(uintptr_t)head.base, (uintptr_t)head.base + used, (ptrdiff_t)((uintptr_t)body - (uintptr_t)head.base),
                      false};
    if (st->host_cur || st->nest || st->loading)
        return PINAX_ERR_FORMAT;
    st->block = body;
    st->block_len = block.len - sizeof head - skip;
    st->needed = 0;
    MOVE(st->ibank), MOVE(st->sbank), MOVE(st->ctrl), MOVE(st->region), MOVE(st->hosts), MOVE(st->handles);
    MOVE(st->head), MOVE(st->words), MOVE(st->globalrecs), MOVE(st->importrecs), MOVE(st->iconst), MOVE(st->sconst);
    MOVE(st->code);
    MOVE(st->word_counts), MOVE(st->imports), MOVE(st->globals), MOVE(st->lines), MOVE(st->localrecs);
    MOVE(st->errs);
    MOVE(st->proven);
    for (uint32_t k = 0; k < st->n_stores && k < PNX_MAX_STORES; ++k)
        MOVE(st->stores[k].ptr);
    MOVE(st->task), MOVE(st->main.ibank), MOVE(st->main.sbank), MOVE(st->main.ctrl), MOVE(st->main_wait.host);
    if (st->symbols.kept && !pnx_symbols_relocate(st, image_moved, &m))
        m.bad = true;
    if (m.bad)
        return PINAX_ERR_FORMAT;
    for (uint32_t k = 0; k < PNX_SEG_COUNT; ++k) { // the segments in the block move; the rest are let go
        const uintptr_t at = (uintptr_t)st->segment[k];
        st->segment[k] = (k == PNX_SEG_CONST || k == PNX_SEG_GLOBAL || k == PNX_SEG_REGION) && at >= m.lo && at <= m.hi
                             ? (const uint8_t *)(at + (uintptr_t)m.by)
                             : empty_bytes;
    }
    st->segment[PNX_SEG_STATIC] = (const uint8_t *)pnx_static_text;
    st->segment[PNX_SEG_REGION] = st->region;
    st->host_segments = 0;
    for (uint32_t k = 0; st->head && k < st->head->n_imports; ++k)
        MOVE(st->imports[k]);
    for (uint32_t k = 0; st->head && k < st->head->n_globals; ++k) {
        pnx_global *g = &st->globals[k];
        if (g->shared) { // what another state lent is not in the image: the host gives it again
            unshared(g);
            continue;
        }
        MOVE(g->own);
        const uintptr_t at = (uintptr_t)g->ptr;
        g->ptr = at >= m.lo && at <= m.hi ? (uint8_t *)(at + (uintptr_t)m.by) : g->own; // bound: back on its own
        for (uint32_t slot = 0; g->kind == PNX_G_TASKS && slot < g->capacity; ++slot) {
            pnx_task *t = (pnx_task *)(void *)g->ptr + slot;
            MOVE(t->ctx.ibank), MOVE(t->ctx.sbank), MOVE(t->ctx.ctrl), MOVE(t->parent);
            MOVE(t->ibank), MOVE(t->sbank), MOVE(t->ctrl), MOVE(t->wait.host);
        }
    }
    if (m.bad)
        return PINAX_ERR_FORMAT;
    // what was the saving process's is let go: host words wait to be given again
    for (uint32_t k = 0; k < st->n_hosts; ++k) {
        pnx_host *h = &st->hosts[k];
        h->ext = NULL;
        h->fn = h->module[0] == '@' ? extern_call : NULL;
        h->user = h->module[0] == '@' ? h : NULL;
    }
    for (uint32_t k = 0; k < st->n_handle_types; ++k)
        st->handle_types[k].close = NULL, st->handle_types[k].user = NULL;
    for (uint32_t k = 0; k < st->handle_slots; ++k) { // closed without telling anyone: the objects were not ours
        if (st->handles[k].type)
            handle_drop(st, k, false);
    }
    st->host_cur = NULL, st->host_ia = NULL, st->host_sa = NULL;
    st->fault_ibank = NULL, st->fault_sbank = NULL;
    st->calls.n = st->fail_n = 0;
    st->calls_text.kept = st->calls_text.fail_kept = false;
    st->nests = NULL;
    __builtin_memset(&st->before_load, 0, sizeof st->before_load);
    st->resolve = NULL, st->resolve_user = NULL;
    st->typed_resolve = NULL, st->typed_user = NULL; // given again; typed_only stays: no untyped fallback (D0116 (15))
    st->diag = config->diag, st->diag_user = config->diag_user;
    st->barrier = NULL, st->barrier_user = NULL; // a function of the process that saved the image
    st->trace = NULL, st->trace_user = NULL;
    st->budget = config->budget;
    st->error_text = "";
    st->eval_n = 0; // the session stack does not survive an image
    st->eval_pending = false;
    st->fault_n = 0;
    st->ptn = (pnx_ptn_found){0}; // the last match (ptn.capture, the groups of rex) does not survive an image
    scrub_cells(st, st->sbank, st->str_slots);
    scrub_cells(st, st->main.sbank, st->main.str_slots);
    for (uint32_t k = 0; st->head && k < st->head->n_globals; ++k) {
        const pnx_global *g = &st->globals[k];
        for (uint32_t slot = 0; g->kind == PNX_G_TASKS && slot < g->capacity; ++slot) {
            pnx_task *t = (pnx_task *)(void *)g->ptr + slot;
            scrub_cells(st, t->sbank, t->str_slots);
            t->ptn = (pnx_ptn_found){0};
        }
    }
    st->from_image = true;
    st->native = NULL; // exported code is attached again, as host words are given again
    native_forget(st);
    st->native_runs = st->native_leaves = st->native_backs = 0;
    st->on_task_fault = NULL; // and so is the task fault callback
    st->on_task_fault_user = NULL;
    st->frozen = st->load_runs = false; // what the saved state lent stays with it
    // operations a run waited for will not be completed by this process: they come back interrupted
    if (st->main_wait.token)
        (void)pinax_complete(st, st->main_wait.token, PINAX_ERR_INTERRUPTED, NULL);
    for (uint32_t k = 0; st->head && k < st->head->n_globals; ++k) {
        const pnx_global *g = &st->globals[k];
        for (uint32_t slot = 0; g->kind == PNX_G_TASKS && slot < g->capacity; ++slot) {
            const pnx_task *t = (pnx_task *)(void *)g->ptr + slot;
            if (t->state == PNX_TASK_WAITING && t->wait.token)
                (void)pinax_complete(st, t->wait.token, PINAX_ERR_INTERRUPTED, NULL);
        }
    }
    st->error_text = "";
    *out = st;
    return PINAX_OK;
}
#undef MOVE

pinax_err pinax_clone(const pinax_state *source, pinax_mem block, pinax_state **out) {
    if (!PNX_CB_ALLOWS_OR_NULL(source, 0))
        return pnx_refused_in_callback(source);
    if (!source || !out)
        return PINAX_ERR_ARGUMENT;
    *out = NULL;
    size_t          written = 0;
    const pinax_err err = pinax_image_save(source, block, &written);
    if (err != PINAX_OK)
        return err;
    const pinax_config config = {.struct_size = sizeof config, .budget = source->budget, .diag = source->diag,
                                 .diag_user = source->diag_user};
    const pinax_err opened = pinax_image_open(block, (pinax_str){(const unsigned char *)block.ptr, written}, &config, out);
    if (opened == PINAX_OK) // the same process: its barrier too, as its diagnostics
        (*out)->barrier = source->barrier, (*out)->barrier_user = source->barrier_user;
    return opened;
}

void pinax_on_barrier(pinax_state *st, void (*barrier)(void *user), void *user) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0)) {
        (void)pnx_refused_in_callback(st);
        return;
    }
    if (st)
        st->barrier = barrier, st->barrier_user = user;
}

pinax_err pinax_clone_with(const pinax_state *source, pinax_mem block, uint32_t flags, pinax_state **out) {
    if (!PNX_CB_ALLOWS_OR_NULL(source, 0))
        return pnx_refused_in_callback(source);
    if (flags & ~(uint32_t)PINAX_CLONE_KEEP_HOSTS)
        return PINAX_ERR_ARGUMENT;
    const pinax_err err = pinax_clone(source, block, out);
    if (err != PINAX_OK || !(flags & PINAX_CLONE_KEEP_HOSTS))
        return err;
    pinax_state *st = *out; // the same tables in the same order: what this process gave the source (RFC-0029 P-L4)
    for (uint32_t k = 0; k < st->n_hosts; ++k) {
        if (st->hosts[k].module[0] == '@') {
            st->hosts[k].ext = source->hosts[k].ext; // its call stays extern_call, its user the clone's record
        } else {
            st->hosts[k].fn = source->hosts[k].fn;
            st->hosts[k].user = source->hosts[k].user;
        }
    }
    for (uint32_t k = 0; k < st->n_handle_types; ++k)
        st->handle_types[k].close = source->handle_types[k].close, st->handle_types[k].user = source->handle_types[k].user;
    st->resolve = source->resolve, st->resolve_user = source->resolve_user;
    st->typed_resolve = source->typed_resolve, st->typed_user = source->typed_user;
    st->native = source->native;
    st->on_task_fault = source->on_task_fault, st->on_task_fault_user = source->on_task_fault_user;
    return PINAX_OK;
}

// A state opened from an image runs only when every host word and extern function of the
// image is given again.
static pinax_err hosts_given(pinax_state *st) {
    for (uint32_t k = 0; st->from_image && k < st->n_hosts; ++k) {
        const pnx_host *h = &st->hosts[k];
        if (h->module[0] == '@' ? !h->ext : !h->fn)
            return fail(st, PINAX_ERR_NOT_FOUND, h->module[0] == '@'
                                                     ? "an extern function of the image is not given again: set a resolver"
                                                     : "a host word of the image is not given again: register it");
    }
    return PINAX_OK;
}

pinax_err pinax_fault_local(const pinax_state *st, uint32_t index, pinax_str *name, pinax_value *out) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_READERS))
        return pnx_refused_in_callback(st);
    if (!st || !name || !out)
        return PINAX_ERR_ARGUMENT;
    if (index >= st->fault_n)
        return PINAX_ERR_NOT_FOUND;
    const struct pnx_faultlocal *l = &st->fault_locals[index];
    *name = (pinax_str){st->fault_pool + l->name, l->name_len};
    *out = (pinax_value){.kind = l->kind, .i = l->i, .s = {st->fault_pool + l->text, l->text_len},
                         .type = {st->fault_pool + l->type, l->type_len}};
    if (l->kind == PINAX_VALUE_ERR)
        out->s = pnx_err_label(st, l->i);
    return PINAX_OK;
}
