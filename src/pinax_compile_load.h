// pinax_compile_load.h - part of the compiler: the declarations kept for the next load, pinax_load and the rest of the API.
// Not a header: pinax_compile.c includes it once, in its place, so that it shares that file's
// translation unit and its static names (RFC-0059 Q8, RFC-0063 section 10).

// ---- the declarations, kept for the next load (RFC-0014, RFC-0026) --------------------------

// The state keeps the compiler's tables for the loads after it, as parts of its own
// (pnx_symbols): while a load is compiled, the compiler's vectors are those parts, and a new entry
// goes into a part's spare capacity. A full part is copied into the working memory at twice the
// size (vec_push), and at the end of the load taken again in the block. So a load costs what it
// brings: the entries of earlier loads are read where they lie, and never written (vec_own).
#define TABLES(X)                                                                                            \
    X(words, wordsym, PNX_SYM_WORDS) X(consts, constant, PNX_SYM_CONSTS) X(globals, globalsym, PNX_SYM_GLOBALS) \
    X(records, record, PNX_SYM_RECORDS) X(fields, field, PNX_SYM_FIELDS) X(btypes, sig, PNX_SYM_BTYPES)         \
    X(dtypes, dtype, PNX_SYM_DTYPES) X(srcmods, name, PNX_SYM_SRCMODS) X(externs, externsym, PNX_SYM_EXTERNS)  \
    X(rtypes, rtype, PNX_SYM_RTYPES)
#define INDEXES(X) X(ix_words, 0) X(ix_consts, 1) X(ix_globals, 2) X(ix_records, 3) X(ix_externs, 4) X(ix_dtypes, 5)

// A module a line of the session opened: the name it wrote, and the module it stands for.
typedef struct opened {
    name alias, real;
} opened;

static const size_t table_item[PNX_SYM_TABLES] = {
#define X(v, t_, k) [k] = sizeof(t_),
    TABLES(X)
#undef X
};

size_t pnx_symbols_bytes(const pinax_state *st, unsigned table) {
    const size_t cap = st->symbols.cap[table];
    return table < PNX_SYM_TABLES ? cap * table_item[table]
           : table == PNX_SYM_OPENED ? cap * sizeof(opened)
                                     : index_bytes((uint32_t)cap);
}

// The kept tables seen as the compiler's vectors.
typedef struct tables {
    vec of[PNX_SYM_TABLES];
} tables;

typedef void name_fn(name *n, void *user);

// Every name of the entries from from[t] on of each table (from NULL: every entry).
static void each_name(const tables *t, const uint32_t *from, name_fn *f, void *user) {
#define FROM(k) (from ? from[k] : 0u)
    for (uint32_t k = FROM(PNX_SYM_WORDS); k < t->of[PNX_SYM_WORDS].n; ++k) {
        wordsym *w = (wordsym *)t->of[PNX_SYM_WORDS].ptr + k;
        f(&w->name, user);
        if (w->inl) // the text of an inline procedure is kept with the names (RFC-0063 K2)
            f(&w->inl_text, user);
    }
    for (uint32_t k = FROM(PNX_SYM_CONSTS); k < t->of[PNX_SYM_CONSTS].n; ++k)
        f(&((constant *)t->of[PNX_SYM_CONSTS].ptr + k)->name, user);
    for (uint32_t k = FROM(PNX_SYM_GLOBALS); k < t->of[PNX_SYM_GLOBALS].n; ++k)
        f(&((globalsym *)t->of[PNX_SYM_GLOBALS].ptr + k)->name, user);
    for (uint32_t k = FROM(PNX_SYM_RECORDS); k < t->of[PNX_SYM_RECORDS].n; ++k)
        f(&((record *)t->of[PNX_SYM_RECORDS].ptr + k)->name, user);
    for (uint32_t k = FROM(PNX_SYM_FIELDS); k < t->of[PNX_SYM_FIELDS].n; ++k)
        f(&((field *)t->of[PNX_SYM_FIELDS].ptr + k)->name, user);
    for (uint32_t k = FROM(PNX_SYM_DTYPES); k < t->of[PNX_SYM_DTYPES].n; ++k)
        f(&((dtype *)t->of[PNX_SYM_DTYPES].ptr + k)->name, user);
    for (uint32_t k = FROM(PNX_SYM_SRCMODS); k < t->of[PNX_SYM_SRCMODS].n; ++k)
        f((name *)t->of[PNX_SYM_SRCMODS].ptr + k, user);
    for (uint32_t k = FROM(PNX_SYM_EXTERNS); k < t->of[PNX_SYM_EXTERNS].n; ++k)
        f(&((externsym *)t->of[PNX_SYM_EXTERNS].ptr + k)->name, user);
#undef FROM
}

static tables kept_tables(const pnx_symbols *s) {
    tables t;
    for (unsigned k = 0; k < PNX_SYM_TABLES; ++k)
        t.of[k] = (vec){s->ptr[k], s->n[k], s->cap[k]};
    return t;
}

// The names of the session's modules from `from` on.
static void each_session_name(pnx_symbols *s, uint32_t from, name_fn *f, void *user) {
    for (uint32_t k = from; k < s->n[PNX_SYM_OPENED]; ++k) {
        opened *o = (opened *)s->ptr[PNX_SYM_OPENED] + k;
        f(&o->alias, user);
        f(&o->real, user);
    }
}

typedef struct relocation {
    void *(*where)(void *user, const void *p);
    void *user;
    bool  bad;
} relocation;

static void *relocated(relocation *r, const void *p) {
    if (!p)
        return NULL;
    void *to = r->where(r->user, p);
    if (!to)
        r->bad = true;
    return to;
}

static void name_relocate(name *n, void *user) {
    if (n->length)
        n->text = relocated(user, n->text);
    else
        n->text = NULL;
}

bool pnx_symbols_relocate(pinax_state *st, void *(*where)(void *user, const void *p), void *user) {
    pnx_symbols *s = &st->symbols;
    relocation   r = {where, user, false};
    bool         names_moved = false;
    for (unsigned k = 0; k < PNX_SYMS; ++k)
        s->ptr[k] = relocated(&r, s->ptr[k]);
    for (uint32_t k = 0; k < s->n_chunks; ++k) {
        uint8_t *const to = relocated(&r, s->chunk[k]);
        names_moved = names_moved || to != s->chunk[k];
        s->chunk[k] = to;
    }
    if (names_moved && !r.bad) { // the names follow their chunks (rarely: chunks only move after a part grew)
        const tables t = kept_tables(s);
        each_name(&t, NULL, name_relocate, &r);
        each_session_name(s, 0, name_relocate, &r);
    }
    return !r.bad;
}

// FNV-1a over the sizes and a few places of what the kept tables hold: an image made by a
// build that lays them out otherwise is refused.
uint64_t pnx_symbols_layout(uint64_t hash) {
    const uint64_t parts[] = {sizeof(wordsym), sizeof(constant), sizeof(globalsym), sizeof(record),
                              sizeof(field), sizeof(sig), sizeof(dtype), sizeof(name), sizeof(externsym), sizeof(rtype),
                              offsetof(wordsym, sig), offsetof(wordsym, writes), offsetof(globalsym, record),
                              offsetof(field, offset), sizeof(opened), MAX_PARAMS, PNX_SYMS, PNX_NAME_CHUNKS};
    for (size_t k = 0; k < sizeof parts / sizeof parts[0]; ++k)
        hash = (hash ^ parts[k]) * 0x100000001b3u;
    return hash;
}

#if !defined(PINAX_NO_COMPILER)
// The tables of the loads before this one, read where they lie; the imports are copied (a few).
static bool take_symbols(comp *c, image *im) {
    const pinax_state *st = c->st;
    const pnx_symbols *s = &st->symbols;
    if (!s->kept)
        return true;
#define X(v, t_, k)                                \
    c->v = (vec){s->ptr[k], s->n[k], s->cap[k]};   \
    c->sym_base[k] = s->n[k];
    TABLES(X)
#undef X
#define X(ix, i) c->ix = (nindex){s->ptr[PNX_SYM_IX + i], s->cap[PNX_SYM_IX + i], s->n[PNX_SYM_IX + i]};
    INDEXES(X)
#undef X
    const pnx_head *h = st->head; // the code and the constants are read in place too
    if (h->n_imports) {
        uint32_t *p = arena_alloc(c, (size_t)h->n_imports * sizeof(uint32_t));
        if (!p)
            return false;
        for (uint32_t k = 0; k < h->n_imports; ++k)
            p[k] = (uint32_t)(st->imports[k] - st->hosts);
        c->imports = (vec){p, h->n_imports, h->n_imports};
    }
    c->base_iconst = h->n_iconst;
    c->base_sconst = h->n_sconst;
    c->base_strbytes = h->n_strbytes;
    c->base_errs = h->n_errs;
    im->base = h->n_code;
    c->base = (struct counts){c->words.n, c->consts.n, c->globals.n, c->records.n, c->dtypes.n, c->externs.n};
    return true;
}

// The entries of a kept table are not written by a load, so that a load that fails leaves them
// as they were: a load that changes one (a `row` of an earlier list counts its rows) works on a
// copy of the table, which it keeps when it is final.
static bool vec_own(comp *c, vec *v, size_t elem, unsigned table) {
    if (!v->n || v->ptr != c->st->symbols.ptr[table])
        return true;
    void *p = arena_alloc(c, (size_t)v->cap * elem);
    if (!p)
        return false;
    __builtin_memcpy(p, v->ptr, (size_t)v->n * elem);
    v->ptr = p;
    return true;
}

// What a load leaves for the loads after it, beside its container: each table that left its part
// (it grew, or was copied to be written), each index made again, and a new chunk of names. They lie
// in the working memory until the loader is done with the container, then are taken in the block.
typedef struct parcel {
    uint8_t *at;      // in the working memory, then where it was parked
    uint8_t *made_at; // in the working memory
    size_t   bytes;
    uint32_t what; // PNX_SYM_*, or PARCEL_CHUNK, or PARCEL_CONTAINER
} parcel;
#define PARCEL_CHUNK     PNX_SYMS
#define PARCEL_CONTAINER (PNX_SYMS + 1)
#define MAX_PARCELS      (PNX_SYMS + 2)

typedef struct keeping {
    parcel      p[MAX_PARCELS];
    uint32_t    n;
    pnx_symbols next; // the kept tables after this load, pointing into the parcels while they lie there
    size_t      name_bytes;
    uint8_t    *name_at;
} keeping;

static void name_size(name *n, void *user) {
    ((keeping *)user)->name_bytes += n->length;
}

static void name_keep(name *n, void *user) {
    keeping *k = user;
    if (!n->length) {
        n->text = NULL;
        return;
    }
    __builtin_memcpy(k->name_at, n->text, n->length);
    n->text = k->name_at;
    k->name_at += n->length;
}


static void parcel_add(keeping *k, void *at, size_t bytes, uint32_t what) {
    k->p[k->n++] = (parcel){at, at, bytes, what};
}

// The tables after this load, made ready to be kept: every name of a new entry (and of the
// session) copied into the names, the parameter names dropped, and the parcels listed.
static bool keep_symbols(comp *c, keeping *k) {
    const pnx_symbols *old = &c->st->symbols;
    tables             now;
#define X(v, t_, i) now.of[i] = c->v;
    TABLES(X)
#undef X
    for (uint32_t i = c->sym_base[PNX_SYM_WORDS]; i < c->words.n; ++i) // the names of parameters stay behind
        ((wordsym *)c->words.ptr + i)->sig.names = NULL;
    for (uint32_t i = c->sym_base[PNX_SYM_BTYPES]; i < c->btypes.n; ++i)
        ((sig *)c->btypes.ptr + i)->names = NULL;
    k->next = old->kept ? *old : (pnx_symbols){.session = NONE};
    k->next.kept = true;
    // this line's session: its number, and the modules opened since the line before (those
    // opened before are kept already, with their names)
    const uint32_t opened_before = old->kept ? old->n[PNX_SYM_OPENED] : 0;
    const uint32_t opened_now = c->eval ? c->n_modules : opened_before;
    if (c->eval) {
        k->next.session = c->module;
        k->next.n_search = c->n_search;
        __builtin_memcpy(k->next.search, c->search, sizeof c->search);
    }
    k->name_bytes = 0;
    each_name(&now, c->sym_base, name_size, k);
    name *hidden = c->renames ? &((wordsym *)c->words.ptr + c->redefine_old)->name : NULL; // RFC-0040 part D
    if (hidden)
        name_size(hidden, k);
    for (uint32_t i = opened_before; i < opened_now; ++i)
        k->name_bytes += c->modules[i].length + c->module_real[i].length;
    if (k->name_bytes) { // in the last chunk while it has room, else in a new one twice its size
        pnx_symbols *s = &k->next;
        const uint32_t last = s->n_chunks - 1;
        if (s->n_chunks && s->chunk_cap[last] - s->chunk_used[last] >= k->name_bytes) {
            k->name_at = s->chunk[last] + s->chunk_used[last];
            s->chunk_used[last] += (uint32_t)k->name_bytes;
        } else {
            size_t cap = s->n_chunks ? (size_t)s->chunk_cap[last] * 2 : 4096;
            if (cap < k->name_bytes)
                cap = (k->name_bytes + 15u) & ~(size_t)15u;
            if (s->n_chunks == PNX_NAME_CHUNKS || cap > UINT32_MAX)
                return error(c, PINAX_ERR_NO_ROOM, "the state holds too many names");
            uint8_t *p = arena_alloc(c, cap);
            if (!p)
                return false;
            parcel_add(k, p, cap, PARCEL_CHUNK);
            k->name_at = p;
            s->chunk[s->n_chunks] = p;
            s->chunk_used[s->n_chunks] = (uint32_t)k->name_bytes;
            s->chunk_cap[s->n_chunks] = (uint32_t)cap;
            ++s->n_chunks;
        }
        each_name(&now, c->sym_base, name_keep, k);
        if (hidden)
            name_keep(hidden, k);
        for (uint32_t i = opened_before; i < opened_now; ++i) {
            name_keep(&c->modules[i], k);
            name_keep(&c->module_real[i], k);
        }
    }
    if (opened_now > opened_before) { // in the part's room, or in a part of room for all
        opened *to = k->next.ptr[PNX_SYM_OPENED];
        if (opened_now > k->next.cap[PNX_SYM_OPENED]) {
            if (!(to = arena_alloc(c, MAX_MODULES * sizeof(opened))))
                return false;
            if (opened_before)
                __builtin_memcpy(to, k->next.ptr[PNX_SYM_OPENED], opened_before * sizeof(opened));
            parcel_add(k, to, MAX_MODULES * sizeof(opened), PNX_SYM_OPENED);
            k->next.ptr[PNX_SYM_OPENED] = to;
            k->next.cap[PNX_SYM_OPENED] = MAX_MODULES;
        }
        for (uint32_t i = opened_before; i < opened_now; ++i)
            to[i] = (opened){c->modules[i], c->module_real[i]};
        k->next.n[PNX_SYM_OPENED] = opened_now;
    }
#define X(v, t_, i)                                                     \
    if (c->v.ptr != old->ptr[i] && c->v.ptr)                            \
        parcel_add(k, c->v.ptr, (size_t)c->v.cap * sizeof(t_), i);      \
    k->next.ptr[i] = c->v.ptr, k->next.n[i] = c->v.n, k->next.cap[i] = c->v.cap;
    TABLES(X)
#undef X
#define X(ix, i)                                                                     \
    if (c->ix.slot != old->ptr[PNX_SYM_IX + i] && c->ix.slot)                        \
        parcel_add(k, c->ix.slot, index_bytes(c->ix.cap), PNX_SYM_IX + i);           \
    k->next.ptr[PNX_SYM_IX + i] = c->ix.slot, k->next.n[PNX_SYM_IX + i] = c->ix.n,   \
    k->next.cap[PNX_SYM_IX + i] = c->ix.cap;
    INDEXES(X)
#undef X
    return true;
}

// Where a name written into the new chunk lies once the chunk is in the block.
typedef struct name_move {
    const uint8_t *lo, *hi;
    ptrdiff_t      by;
} name_move;

static void name_follow(name *n, void *user) {
    const name_move *m = user;
    if (n->length && n->text >= m->lo && n->text < m->hi)
        n->text += m->by;
}

// The parcels, taken in the block now that the loader is done: the tables point at them.
static bool place_parcels(pinax_state *st, keeping *k, const uint32_t *from) {
    name_move moved = {NULL, NULL, 0};
    for (uint32_t i = 0; i < k->n; ++i) {
        parcel *p = &k->p[i];
        if (p->what == PARCEL_CONTAINER)
            continue;
        uint8_t *to = pnx_take(st, p->bytes, 16);
        if (!to)
            return false;
        __builtin_memcpy(to, p->at, p->bytes);
        if (p->what == PARCEL_CHUNK) {
            k->next.chunk[k->next.n_chunks - 1] = to;
            moved = (name_move){p->made_at, p->made_at + p->bytes, to - p->made_at};
        } else {
            k->next.ptr[p->what] = to;
        }
    }
    if (moved.lo) { // the new entries' names, and the session's, lie in the new chunk
        const tables t = kept_tables(&k->next);
        each_name(&t, from, name_follow, &moved);
        each_session_name(&k->next, 0, name_follow, &moved);
    }
    return true;
}

#endif // !PINAX_NO_COMPILER

// The names lie in the declaration tables, or, in a state that loaded bytecode, among the string constants.
static uint32_t module_count(const pinax_state *st) {
    return st->symbols.kept ? st->symbols.n[PNX_SYM_SRCMODS] : st->head ? st->head->n_modules : 0;
}

pinax_str pnx_module_name(const pinax_state *st, uint32_t number) {
    if (number < module_count(st)) {
        if (st->symbols.kept) {
            const name *n = (const name *)st->symbols.ptr[PNX_SYM_SRCMODS] + number;
            if (n->length)
                return (pinax_str){(const unsigned char *)n->text, n->length};
        } else {
            const pnx_sconst rec = st->sconst[st->head->first_module + number];
            if (rec.length)
                return (pinax_str){st->segment[PNX_SEG_CONST] + rec.offset, rec.length};
        }
    }
    return (pinax_str){(const unsigned char *)"", 0};
}

uint32_t pnx_module_number(const pinax_state *st, const char *text, size_t length) {
    for (uint32_t k = 0, n = module_count(st); length && k < n; ++k) {
        const pinax_str m = pnx_module_name(st, k);
        if (m.len == length && __builtin_memcmp(m.ptr, text, length) == 0)
            return k;
    }
    return UINT32_MAX;
}

#if !defined(PINAX_NO_COMPILER)
// The name a source is loaded under is the name of its module when it is written like a name.
static bool module_name(const char *file, size_t *length) {
    size_t n = 0;
    for (; file[n]; ++n) {
        const char ch = file[n];
        const bool letter = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
        if (!letter && !(n && ch >= '0' && ch <= '9'))
            return false;
    }
    *length = n;
    return n > 0 && n <= 31;
}

#endif // !PINAX_NO_COMPILER

// What the last pinax_eval() left (pinax.h).
uint32_t pinax_eval_count(const pinax_state *st) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_READERS)) {
        (void)pnx_refused_in_callback(st);
        return 0;
    }
    return st ? st->eval_n : 0;
}

void pinax_eval_clear(pinax_state *st) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0)) {
        (void)pnx_refused_in_callback(st);
        return;
    }
    if (st)
        st->eval_n = 0;
}

pinax_err pinax_eval_value(const pinax_state *st, uint32_t index, pinax_value *out) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, PNX_CB_READERS))
        return pnx_refused_in_callback(st);
    if (!st || !out)
        return PINAX_ERR_ARGUMENT;
    if (index >= st->eval_n)
        return PINAX_ERR_NOT_FOUND;
#if defined(PINAX_NO_COMPILER) // no line was evaluated: there is no value (an image or a clone carries none)
    return PINAX_ERR_NOT_FOUND;
#else
    const tid type = st->eval_type[index];
    // the type's name, from the declarations the state keeps
    comp view = {.st = (pinax_state *)st};
    const pnx_symbols *t = &st->symbols;
    if (t->kept) {
        view.globals = (vec){t->ptr[PNX_SYM_GLOBALS], t->n[PNX_SYM_GLOBALS], t->cap[PNX_SYM_GLOBALS]};
        view.dtypes = (vec){t->ptr[PNX_SYM_DTYPES], t->n[PNX_SYM_DTYPES], t->cap[PNX_SYM_DTYPES]};
    }
    const name n = type_name(&view, type);
    const tid base = base_of(&view, type);
    *out = (pinax_value){.kind = bank_of(type) == BANK_S ? PINAX_VALUE_STR : base == TY_BOOL ? PINAX_VALUE_BOOL
                                 : base == TY_ERR ? PINAX_VALUE_ERR : PINAX_VALUE_INT,
                         .i = st->eval_int[index], .s = {st->eval_bytes[index], st->eval_len[index]},
                         .type = {(const unsigned char *)n.text, n.length}};
    if (out->kind == PINAX_VALUE_ERR)
        out->s = pnx_err_label(st, out->i);
    return PINAX_OK;
#endif
}

#if !defined(PINAX_NO_COMPILER)
// A list that `truncate` cuts back may not have its rows kept anywhere they would outlive the
// cut: in a field, a global, a named row or an index (RFC-0017 section 3.2). A row kept in a
// local is checked when it is used (range).
// The word number of a call: a call of a word announced by forward is resolved by now.
static uint32_t called(const comp *c, uint32_t index) {
    return index & FWD_MARK ? ((const fwd *)c->fwds.ptr + (index & ~FWD_MARK))->index : index;
}

static bool truncs_ok(comp *c) {
    wordsym *words = c->words.ptr;
    for (bool changed = true; changed;) { // a word that gives its list on to one that truncates (changes) it does too
        changed = false;
        for (uint32_t k = 0; k < c->tedges.n; ++k) {
            const trunc_edge e = ((const trunc_edge *)c->tedges.ptr)[k];
            const uint32_t callee = called(c, e.callee);
            if (callee != NONE && (words[callee].truncs >> e.callee_param & 1u) && !(words[e.word].truncs >> e.param & 1u)) {
                words[e.word].truncs |= (uint16_t)(1u << e.param);
                changed = true;
            }
            if (callee != NONE && (words[callee].writes >> e.callee_param & 1u) && !(words[e.word].writes >> e.param & 1u)) {
                words[e.word].writes |= (uint16_t)(1u << e.param);
                changed = true;
            }
        }
    }
    if (c->redefine_new != NONE && !c->renames && (words[c->redefine_new].truncs & ~words[c->redefine_old].truncs))
        return error(c, PINAX_ERR_TYPE, "redefine cannot make the procedure truncate a list parameter the old one did not "
                                        "truncate: the lists given to it were checked against the old one");
    if (c->redefine_new != NONE && !c->renames && (words[c->redefine_new].writes & ~words[c->redefine_old].writes))
        return error(c, PINAX_ERR_TYPE, "redefine cannot make the procedure change a collection parameter the old one only "
                                        "read: shared collections may have been given to it");
    for (uint32_t k = 0; k < c->lends.n; ++k) {
        const trunc_site t = ((const trunc_site *)c->lends.ptr)[k];
        const uint32_t   callee = called(c, t.word);
        if (callee == NONE || (words[callee].writes >> t.param & 1u))
            return error_at(c, PINAX_ERR_TYPE, t.line, t.column,
                            "a shared collection is read-only: the procedure it is given to changes this parameter");
    }
    for (uint32_t k = 0; k < c->truncs.n; ++k) {
        const trunc_site t = ((const trunc_site *)c->truncs.ptr)[k];
        if (t.word != NONE && (called(c, t.word) == NONE || !(words[called(c, t.word)].truncs >> t.param & 1u)))
            continue;
        const tid        row = row_type(t.global);
        bool             kept = false;
        for (uint32_t i = 0; !kept && i < c->fields.n; ++i)
            kept = ((const field *)c->fields.ptr)[i].type == row;
        for (uint32_t i = 0; !kept && i < c->globals.n; ++i) {
            const globalsym *g = (const globalsym *)c->globals.ptr + i;
            kept = i != t.global && ((g->kind == GK_INDEX && g->table == t.global) ||
                                     (g->kind != GK_INDEX && g->record == NONE && g->type == row));
        }
        for (uint32_t i = 0; !kept && i < c->consts.n; ++i)
            kept = ((const constant *)c->consts.ptr)[i].type == row;
        if (kept)
            return error_at(c, PINAX_ERR_TYPE, t.line, t.column,
                            t.word == NONE && t.param ? "this list's rows are kept by a field, a global, a collection, a named row or an index; "
                                                        "it is not given to a procedure value, which may truncate it or move its rows"
                            : t.word == NONE ? "this list's rows are kept by a field, a global, a collection, a named row or an index; it cannot be truncated, nor its rows moved"
                                           : "this list's rows are kept by a field, a global, a collection, a named row or an index; the procedure it "
                                             "is given to truncates it or moves its rows");
    }
    return true;
}

// Appends `piece` to the text of `cap` bytes that holds `at`; what does not fit is left out.
static size_t put_piece(char *text, size_t at, size_t cap, const char *piece) {
    for (; *piece && at < cap; ++piece)
        text[at++] = *piece;
    return at;
}

static pinax_err load_source(pinax_state *st, const char *file, pinax_str source, uint32_t mode, bool eval) {
    if (!st || (!source.ptr && source.len))
        return PINAX_ERR_ARGUMENT;
    if (st->suspended || st->host_cur) {
        st->error_text = "a run is suspended or a host procedure is running; finish it before loading";
        return PINAX_ERR_STATE;
    }
    if (st->frozen) {
        st->error_text = "the state lent a global with pinax_share: it does not change any more";
        return PINAX_ERR_STATE;
    }
    if (st->head && !st->symbols.kept) {
        st->error_text = "a state that loaded bytecode takes no source after it";
        return PINAX_ERR_STATE;
    }
    if (mode != PINAX_LOAD_CODE && mode != PINAX_LOAD_DATA)
        return PINAX_ERR_ARGUMENT;
    if (source.len > UINT32_MAX) {
        st->error_text = "the source is longer than 4 GiB";
        return PINAX_ERR_ARGUMENT;
    }
    const pnx_program before = pnx_program_now(st);

    // the unused tail of the block is the compiler's working memory
    uint8_t *const tail = st->block + ((st->used + 15u) & ~(size_t)15u);
    uint8_t *const end = st->block + st->block_len;
    comp      c = {.st = st, .file = file ? file : "", .data_only = mode == PINAX_LOAD_DATA, .path_global = NONE,
                   .eval = eval,
                   .redefine_old = NONE, .inl_def = NONE,
                   .redefine_new = NONE};
    c.arena = tail < end ? tail : end;
    c.arena_end = end;
    c.lx = &c.lexer;
    pnx_lex_init(&c.lexer, source.ptr, source.len);

    image    im = {0};
    bool     has_top = false;
    uint8_t *container = NULL;
    size_t   length = 0;
    keeping  keep = {0};
    bool     kept = false;
    c.word_fn = arena_alloc(&c, sizeof(fn));
    c.top_fn = c.word_fn ? arena_alloc(&c, sizeof(fn)) : NULL;
    if (c.top_fn && take_symbols(&c, &im)) {
        // this module: the number after those loaded, and its name when the host gave one
        name   self = {0};
        size_t self_len = 0;
        if (module_name(c.file, &self_len)) {
            uint8_t *text = arena_alloc(&c, self_len);
            if (text) {
                __builtin_memcpy(text, c.file, self_len);
                self = (name){(void *)text, (uint32_t)self_len};
            }
        }
        const pnx_symbols *kept_before = &st->symbols;
        const bool         resumed = eval && kept_before->kept && kept_before->session != NONE;
        if (resumed) { // a further line of the session: its module, and the modules it has opened
            c.module = (uint16_t)kept_before->session;
            c.n_modules = kept_before->n[PNX_SYM_OPENED];
            for (uint32_t k = 0; k < c.n_modules; ++k) {
                const opened *o = (const opened *)kept_before->ptr[PNX_SYM_OPENED] + k;
                c.modules[k] = o->alias;
                c.module_real[k] = o->real;
            }
            c.n_search = kept_before->n_search; // and its search order
            __builtin_memcpy(c.search, kept_before->search, sizeof c.search);
        } else {
            c.module = (uint16_t)c.srcmods.n;
        }
        name *slot = c.err == PINAX_OK && !resumed ? vec_push(&c, &c.srcmods, sizeof(name)) : NULL;
        if (slot) {
            *slot = self;
            bool taken = self.length && (standard_module(self) || source_module(&c, self) != NONE);
            for (uint32_t k = 0; self.length && !taken && k < st->n_hosts; ++k)
                taken = name_eq(cname(st->hosts[k].module), self);
            if (taken)
                error_at(&c, PINAX_ERR_STATE, 0, 0, "a module of this name is already loaded or registered");
            else if (c.module > 255)
                error_at(&c, PINAX_ERR_NO_ROOM, 0, 0, "a state holds at most 256 sources");
        }
    }
    if (c.err == PINAX_OK && c.top_fn) {
        fn_reset(c.word_fn, false);
        fn_reset(c.top_fn, true);
        static const sig no_results = {0};
        c.top_fn->sig = &no_results;
        c.f = c.top_fn;
        if (compile(&c, &im, &has_top) && truncs_ok(&c) && serialize(&c, &im, &container, &length))
            kept = keep_symbols(&c, &keep);
    }
    if (c.err != PINAX_OK) {
        if (c.message == c.note) { // made on this stack: the state keeps its own copy
            static_assert(sizeof c.note <= sizeof st->where, "a note fits where");
            __builtin_memcpy(st->where, c.note, sizeof c.note);
            c.message = st->where;
        }
        st->error_text = c.message;
        st->n_hosts = before.n_hosts;
        if (eval && c.unfinished) { // the host reads on and gives the longer text
            st->error_text = "unfinished: the text ends inside a definition or a block";
            return PINAX_ERR_SYNTAX;
        }
        if (st->diag) {
            const pinax_str name = {(const unsigned char *)c.file, __builtin_strlen(c.file)};
            const pinax_str text = {(const unsigned char *)c.message, __builtin_strlen(c.message)};
            PNX_CALL_OUT(st, PNX_CB_DIAG, st->diag(st->diag_user, name, c.line, c.column, text));
        }
        return c.err;
    }

    // what the line of a session leaves, and whether it declared anything worth keeping
    const uint32_t n_values = eval ? c.eval_sig.n_out : 0;
    const uint32_t n_inputs = eval ? c.eval_sig.n_in : 0;
    st->eval_next_n = n_values;
    st->eval_next_text = 0;
    for (uint32_t k = 0; k < n_values; ++k) {
        st->eval_next_type[k] = c.eval_sig.out[k];
        st->eval_next_text |= (uint16_t)((bank_of(c.eval_sig.out[k]) == BANK_S ? 1u : 0u) << k);
    }
    const pnx_symbols *session_before = &st->symbols;
    const bool         declared = !eval || c.words.n != c.base.words + (has_top ? 1u : 0u) || c.consts.n != c.base.consts ||
                                  c.globals.n != c.base.globals || c.records.n != c.base.records ||
                                  c.dtypes.n != c.base.dtypes || c.externs.n != c.base.externs ||
                                  !session_before->kept || session_before->session == NONE ||
                                  c.n_modules != session_before->n[PNX_SYM_OPENED] ||
                                  c.n_search != session_before->n_search ||
                                  __builtin_memcmp(c.search, session_before->search, c.n_search) != 0;
    (void)kept;

    // The container and the parcels move to the very end of the block, out of the way of the
    // loader, which takes its room from the front; the block is shortened for that moment. They
    // move in the order of their places, the highest first, each to above the next, so that none
    // is written over before it moved (all lie 8-byte aligned in the working memory).
    parcel_add(&keep, container, length, PARCEL_CONTAINER);
    for (uint32_t i = 1; i < keep.n; ++i) { // by place, highest first; a handful
        const parcel p = keep.p[i];
        uint32_t     j = i;
        while (j > 0 && keep.p[j - 1].at < p.at)
            keep.p[j] = keep.p[j - 1], --j;
        keep.p[j] = p;
    }
    uint8_t *top = end, *lowest_kept = end;
    size_t   parcel_bytes = 0;
    for (uint32_t i = 0; i < keep.n; ++i) {
        parcel *p = &keep.p[i];
        top = (uint8_t *)((uintptr_t)(top - p->bytes) & ~(uintptr_t)7u);
        __builtin_memmove(top, p->at, p->bytes);
        p->at = top;
        if (p->what == PARCEL_CONTAINER)
            container = top;
        else
            lowest_kept = top, parcel_bytes += p->bytes;
    }
    const size_t full = st->block_len;
    st->block_len = (size_t)(top - st->block);
    const pinax_str bytes = {container, length};
    pinax_err err = pnx_load_container(st, bytes);
    if (err == PINAX_OK) {
        st->block_len = (size_t)(lowest_kept - st->block);
        if (!place_parcels(st, &keep, c.sym_base)) {
            pnx_program_restore(st, &before);
            st->error_text = "block too small for the code and its globals";
            err = PINAX_ERR_NO_ROOM;
        }
    }
    st->block_len = full;
    if (err == PINAX_ERR_NO_ROOM)
        st->needed += length + parcel_bytes;
    if (err != PINAX_OK)
        return err;
    st->symbols = keep.next;
    if (c.renames && st->diag) { // the words that still call the old body (RFC-0040 part D)
        uint32_t       who[8];
        const uint32_t n = pnx_callers_of(st, c.redefine_old, who, 8);
        if (n) { // "3 procedures still call the old sq: cube, quad, tri"
            char   text[400];
            size_t at = 0;
            char   count[12];
            size_t digits = 0;
            for (uint32_t v = n; v || !digits; v /= 10)
                count[digits++] = (char)('0' + v % 10);
            while (digits)
                text[at++] = count[--digits];
            at = put_piece(text, at, sizeof text, n == 1 ? " procedure still calls the old " : " procedures still call the old ");
            at = put_piece(text, at, sizeof text, st->words[c.redefine_new].name);
            at = put_piece(text, at, sizeof text, ":");
            for (uint32_t k = 0; k < n && k < 8; ++k) {
                at = put_piece(text, at, sizeof text, k ? ", " : " ");
                at = put_piece(text, at, sizeof text, st->words[who[k]].name);
            }
            if (n > 8)
                at = put_piece(text, at, sizeof text, ", ...");
            const pinax_str file = {(const unsigned char *)c.file, __builtin_strlen(c.file)};
            PNX_CALL_OUT(st, PNX_CB_DIAG, st->diag(st->diag_user, file, 0, 0, (pinax_str){(const unsigned char *)text, at}));
        }
    }
    if (eval && c.cleared && !has_top) // `clear` alone: the session stack is empty
        st->eval_n = 0;
    if (has_top && st->export_only) // pnx export-c: the code as it stands right before it would run (RFC-0028)
        return PINAX_OK;

    if (has_top) { // code outside definitions runs once, now
        const uint64_t budget = st->budget;
        if (mode == PINAX_LOAD_DATA) // its stores run on a small budget of their own, not the host's
            st->budget = 1024 + 16 * (uint64_t)source.len;
        int64_t    ints[MAX_PARAMS], in_ints[MAX_PARAMS];
        pinax_str  strs[MAX_PARAMS], in_strs[MAX_PARAMS];
        pinax_args values = {.i = in_ints, .s = in_strs, .ri = ints, .rs = strs};
        for (uint32_t k = 0, ni = 0, ns = 0; k < n_inputs; ++k) { // the session stack, each bank on its own
            if (bank_of(st->eval_type[k]) == BANK_S)
                in_strs[ns++] = (pinax_str){st->eval_bytes[k], st->eval_len[k]};
            else
                in_ints[ni++] = st->eval_int[k];
        }
        st->load_runs = true;
        err = pinax_run(st, st->head->n_words - 1, n_values || n_inputs ? &values : NULL);
        st->load_runs = false;
        st->budget = budget;
        if (err != PINAX_SUSPENDED && err != PINAX_WAITING && st->barrier) // the end of load code is a dot (RFC-0040 part F)
            PNX_CALL_OUT(st, PNX_CB_BARRIER, st->barrier(st->barrier_user));
        if (err == PINAX_OK && eval) // what the line left becomes the session stack
            err = pnx_session_keep(st, ints, strs);
        else if (eval && (err == PINAX_SUSPENDED || err == PINAX_WAITING))
            st->eval_pending = true; // kept when the line ends (pinax_resume)
        if (mode == PINAX_LOAD_DATA && err == PINAX_SUSPENDED) {
            st->error_text = "the data source did not finish inside its budget";
            err = PINAX_ERR_STATE;
        }
        if (err == PINAX_SUSPENDED || err == PINAX_WAITING) { // pinax_resume() finishes the load, or undoes it on a fault
            st->loading = true;
            st->before_load = before;
        }
        if (err != PINAX_OK && err != PINAX_SUSPENDED && err != PINAX_WAITING) {
            // a fault while loading: what this load added does not stay, as after any other load error
            const char *text = st->error_text;
            pnx_program_restore(st, &before);
            st->error_text = text;
        }
    }
    // a line that only ran code leaves the program as it was, unless a task it spawned still
    // lives in that code. What the line did to the globals stays: their storage is shared, and
    // their state (a list's length, a queue's head) is copied back into the older table.
    if (err == PINAX_OK && !declared && !pnx_tasks_alive(st)) {
        if (before.counts.n_globals && before.globals != st->globals) // the part may have grown elsewhere
            __builtin_memcpy(before.globals, st->globals, (size_t)before.counts.n_globals * sizeof(pnx_global));
        pnx_program_restore(st, &before);
    } else if (err == PINAX_OK) { // the load is final: what it traded stays, and the dead room goes
        pnx_load_done(st);
    }
    return err;
}

pinax_err pinax_load(pinax_state *st, const char *file, pinax_str source, uint32_t mode) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    return load_source(st, file, source, mode, false);
}

pinax_err pinax_eval(pinax_state *st, pinax_str line) {
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    return load_source(st, "(eval)", line, PINAX_LOAD_CODE, true);
}
#else // PINAX_NO_COMPILER: the state runs what pinax_load_bytecode and pinax_image_open give it
static pinax_err no_compiler(pinax_state *st) {
    if (!st)
        return PINAX_ERR_ARGUMENT;
    st->error_text = "this build loads compiled code only";
    return PINAX_ERR_STATE;
}

pinax_err pinax_load(pinax_state *st, const char *file, pinax_str source, uint32_t mode) {
    (void)file, (void)source, (void)mode;
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    return no_compiler(st);
}

pinax_err pinax_eval(pinax_state *st, pinax_str line) {
    (void)line;
    if (!PNX_CB_ALLOWS_OR_NULL(st, 0))
        return pnx_refused_in_callback(st);
    return no_compiler(st);
}
#endif
