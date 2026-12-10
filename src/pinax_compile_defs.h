// pinax_compile_defs.h - part of the compiler: definitions and declarations.
// Not a header: pinax_compile.c includes it once, in its place, so that it shares that file's
// translation unit and its static names (RFC-0059 Q8, RFC-0063 section 10).

// ---- definitions --------------------------------------------------------------------------

static bool remap(comp *c, uint32_t kind, uint32_t *value, const uint8_t locals[2]) {
    if (kind != PNX_K_I && kind != PNX_K_S)
        return true;
    if (*value >= SLOT0) {
        *value = *value - SLOT0 + locals[kind == PNX_K_S];
        if (*value > 255)
            return syntax(c, "this procedure needs more than 256 registers of one bank; split it");
    }
    return true;
}

// Rewrites the virtual register numbers of one body now that its local count is known.
static bool finish_registers(comp *c, fn *f, uint16_t cells[2]) {
    for (uint32_t i = 0; i < f->code.n;) {
        uint32_t *w = code_at(f, i);
        const uint32_t op = *w & 0xffu;
        const pnx_opinfo info = pnx_ops_info[op];
        uint32_t a = (*w >> 8) & 0xffu, b = (*w >> 16) & 0xffu, cc = *w >> 24;
        if (op == PNX_CALL || op == PNX_HCALL || op == PNX_HCALLF || op == PNX_CALLR) {
            if (!remap(c, PNX_K_I, &a, f->maxloc) || !remap(c, PNX_K_S, &b, f->maxloc) ||
                (op == PNX_CALLR && !remap(c, PNX_K_I, &cc, f->maxloc)))
                return false;
            *w = PNX_ABC(op, a, b, cc);
        } else if (info.shape == PNX_F_ABC) {
            if (!remap(c, info.a, &a, f->maxloc) || !remap(c, info.b, &b, f->maxloc) ||
                !remap(c, info.c, &cc, f->maxloc))
                return false;
            *w = PNX_ABC(op, a, b, cc);
        } else if (info.shape != PNX_F_AX) {
            if (!remap(c, info.a, &a, f->maxloc))
                return false;
            *w = (*w & ~0xff00u) | a << 8;
        }
        if (info.second == PNX_X_SREG) { // the second word names a register too
            uint32_t x = w[1];
            if (!remap(c, PNX_K_S, &x, f->maxloc))
                return false;
            w[1] = x;
        }
        i += info.second ? 2 : 1;
    }
    for (int bank = 0; bank < 2; ++bank) {
        const uint32_t n = (uint32_t)f->maxloc[bank] + f->maxslot[bank];
        if (n > 256)
            return syntax(c, "this procedure needs more than 256 registers of one bank; split it");
        cells[bank] = (uint16_t)n;
    }
    return true;
}

static void fn_reset(fn *f, bool is_top) {
    // the storage of the body before stays for the next one: its code, lines and debug records,
    // and the block records taken so far
    const vec code = f->code, lines = f->lines, dlocals = f->dlocals;
    block *blocks[MAX_BLOCKS];
    __builtin_memcpy(blocks, f->blocks, sizeof blocks);
    __builtin_memset(f, 0, sizeof *f);
    __builtin_memcpy(f->blocks, blocks, sizeof blocks);
    f->code = code;
    f->code.n = 0;
    f->lines = lines;
    f->lines.n = 0;
    f->dlocals = dlocals;
    f->dlocals.n = 0;
    f->def_at = NONE;
    f->tail_at = NONE;
    f->is_top = is_top;
}

// The inputs of the body in c->f are the first registers of its window: named ones become
// locals, bare ones start on the stack and are read from those registers.
static bool bind_inputs(comp *c, const sig *s) {
    fn *f = c->f;
    // a word that takes a mark cannot tell whether its str inputs were made after it: they
    // count as made after it, so that releasing the mark takes them too
    for (uint32_t k = 0; k < s->n_in; ++k)
        f->marks = s->in[k] == TY_MARK ? 1 : f->marks;
    for (uint32_t k = 0; k < s->n_in; ++k) {
        const int bank = bank_of(s->in[k]);
        local *l = &f->locals[f->n_locals++];
        *l = (local){.name = sig_in_name(s, k), .type = s->in[k], .reg = f->nloc[bank]++,
                     .state = s->in_owned[k] ? L_OWNS : L_PLAIN, .born = f->marks};
        if (!debug_local(c, l, 0))
            return false;
        if (l->name.length) {
            for (uint32_t j = 0; j + 1 < f->n_locals; ++j) {
                if (f->locals[j].name.length && name_eq(f->locals[j].name, l->name))
                    return type_error(c, "two parameters have the same name");
            }
            const name pn = l->name;
            l->name.length = 0; // not yet visible to the check below
            const bool free_name = name_is_free(c, pn);
            l->name = pn;
            if (!free_name)
                return false;
        } else if (!push(c, (entry){.type = l->type, .kind = E_LOCAL, .reg = l->reg, .src = (uint8_t)f->n_locals})) {
            return false;
        }
    }
    f->maxloc[0] = f->nloc[0];
    f->maxloc[1] = f->nloc[1];
    return true;
}

// The registers of the finished body in `f` and the size of its window, into word `index`.
static void put_text(char *out, size_t cap, name n);

static bool finish_word(comp *c, fn *f, uint32_t index) {
    for (uint32_t k = 0; k < f->dlocals.n; ++k) { // the debug records of its locals
        const dlocal *d = (const dlocal *)f->dlocals.ptr + k;
        const uint32_t to = d->to == NONE || d->to > f->code.n ? f->code.n : d->to;
        if (d->from >= to)
            continue;
        pnx_localrec *rec = vec_push(c, &c->localrecs, sizeof(pnx_localrec));
        if (!rec)
            return false;
        const tid base = base_of(c, d->type);
        *rec = (pnx_localrec){.word = index, .from = d->from, .to = to, .bank = (uint8_t)(bank_of(d->type) == BANK_S),
                              .reg = d->reg,
                              .kind = bank_of(d->type) == BANK_S ? PINAX_VALUE_STR : base == TY_BOOL ? PINAX_VALUE_BOOL
                                    : base == TY_ERR ? PINAX_VALUE_ERR : PINAX_VALUE_INT};
        put_text(rec->name, sizeof rec->name, d->name);
        put_text(rec->type, sizeof rec->type, type_name(c, d->type));
    }
    wordsym *w = (wordsym *)c->words.ptr + index;
    uint32_t in[2], out[2];
    count_sig(&w->sig, in, out);
    if (!finish_registers(c, f, w->cells))
        return false;
    for (int bank = 0; bank < 2; ++bank) { // the loader wants room for arguments and results
        const uint32_t least = in[bank] > out[bank] ? in[bank] : out[bank];
        if (w->cells[bank] < least)
            w->cells[bank] = (uint16_t)least;
    }
    return true;
}

// do ( effect ) body end , not followed by a combining word: a block that is a value. It
// becomes a word of its own, sees no local of the code around it, and its number is the value.
static bool value_block(comp *c, const sig *bs, uint32_t line, uint32_t column) {
    if (c->data_only)
        return error_at(c, PINAX_ERR_SYNTAX, line, column, "a data source holds no blocks");
    if (c->nested == MAX_NESTED)
        return error_at(c, PINAX_ERR_SYNTAX, line, column, "value blocks are nested too deeply");
    fn *outer = c->f, *f = c->block_fn[c->nested];
    if (!f) {
        f = c->block_fn[c->nested] = arena_alloc(c, sizeof(fn));
        if (!f)
            return false;
    }
    wordsym *w = vec_push(c, &c->words, sizeof(wordsym));
    if (!w)
        return false;
    const uint32_t index = c->words.n - 1;
    __builtin_memset(w, 0, sizeof *w);
    w->name = cname("(block)");
    w->sig = *bs;
    tid type;
    if (!block_type(c, bs, &type))
        return false;
    fn_reset(f, false);
    f->bare = c->bare_block;
    c->bare_block = false;
    f->own_sig = *bs;
    f->sig = &f->own_sig;
    c->f = f;
    ++c->nested;
    if (!bind_inputs(c, &f->own_sig))
        return false;
    while (!(is_word(c, PNX_KW_end) && f->n_blocks == 0)) {
        if (c->tok.kind == PNX_T_END)
            return syntax(c, "the block is not closed by end");
        if (!body_token(c))
            return false;
    }
    if (!f->dead && !emit_return(c))
        return false;
    if (!finish_word(c, f, index))
        return false;
    // keep the code until the word around it is stored
    pending_code *keep = vec_push(c, &c->pending, sizeof(pending_code));
    uint32_t *copy = keep ? arena_alloc(c, (size_t)f->code.n * 8 + 8) : NULL;
    if (!copy)
        return false;
    __builtin_memcpy(copy, f->code.ptr, (size_t)f->code.n * 4);
    __builtin_memcpy(copy + f->code.n, f->lines.ptr, (size_t)f->code.n * 4);
    *keep = (pending_code){index, f->code.n, copy, copy + f->code.n};
    --c->nested;
    c->f = outer;
    return push(c, (entry){.type = type, .kind = E_CONST, .value = (int64_t)index + 1}) && advance(c); // past the end (the number plus one: RFC-0055)
}

// word NAME ( effect ) body end        test NAME body end
// A test is a word without inputs and results, stored under the name "test.NAME" so that it
// cannot be called from the source and the tool that runs tests can find it.
static bool definition(comp *c, bool is_test) {
    const bool inl = c->inlining; // inline def (RFC-0063)
    c->inlining = false;
    c->new_def = is_word(c, PNX_KW_def);
    if (!c->new_def && !is_test)
        return syntax(c, "word is now def: def name parameters gives results do ... end");
    if (c->top_fn->n_blocks)
        return syntax(c, "a definition does not belong inside a block");
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, is_test ? "test is followed by the name of the test" : "word is followed by the name of the new word");
    name n = tok_name(c);
    if (is_test) {
        if (n.length > 26)
            return syntax(c, "a test name is at most 26 bytes long");
        uint8_t *text = arena_alloc(c, n.length + 5);
        if (!text)
            return false;
        __builtin_memcpy(text, "test.", 5);
        __builtin_memcpy(text + 5, n.text, n.length);
        n = (name){text, n.length + 5};
        if (find_word(c, n, NULL))
            return type_error(c, "a test of this name is already defined");
    } else if (c->redefining || (c->eval && find_word(c, n, NULL) && find_word(c, n, NULL) - (wordsym *)c->words.ptr <
                                                                         (ptrdiff_t)c->base.words)) {
        // `word NAME` with the name of a word an earlier line of the session defined redefines it
        // (RFC-0040 part D); `redefine word NAME` says the same
        c->redefining = true;
        if (pnx_tasks_alive(c->st)) // the code of the words moves; a task's places in it would not
            return error(c, PINAX_ERR_STATE, "redefine waits until no task is alive (run_all, or cancel them)");
        uint32_t old;
        if (!find_word(c, n, &old) || old >= c->base.words)
            return type_error(c, "redefine replaces a procedure that an earlier line of the session defined");
        if (inl || ((const wordsym *)c->words.ptr + old)->inl)
            return syntax(c, "an inline procedure is not redefined: the places it was expanded in keep its body");
        if (c->redefine_old != NONE)
            return syntax(c, "one redefine in a text");
        c->redefine_old = old;
        c->old_name = n;
        n = cname("(replaced)");
    } else if (name_is_global(c, n) && !(find_fwd(c, n, NULL) && find_fwd(c, n, NULL)->index == NONE) &&
               !(c->exporting && core_proc(n) && !find_word(c, n, NULL) && !find_fwd(c, n, NULL))) {
        // an exported procedure may take the name of a core procedure (RFC-0064 I1); every other name stays refused
        return c->eval && find_word(c, n, NULL) ? type_error(c, "a procedure of this name is defined earlier in this text")
                                                : defined_twice(c, n);
    }
    if (n.length > 31)
        return syntax(c, "a procedure name is at most 31 bytes long");
    if (!advance(c))
        return false;
    wordsym *w = vec_push(c, &c->words, sizeof(wordsym));
    if (!w)
        return false;
    __builtin_memset(w, 0, sizeof *w);
    w->name = n;
    c->def_index = c->words.n - 1;
    c->inline_sig = inl;
    c->inl_blocks = 0;
    if (!is_test && !parse_sig(c, &w->sig, c->new_def ? PNX_KW_do : 0))
        return false;
    c->inline_sig = false;
    if (inl && !inline_sig_check(c, w))
        return false;
    if ((c->new_def || is_test) && !is_word(c, PNX_KW_do))
        return syntax(c, is_test ? "test NAME is followed by do: test name do ... end" : "the body of a def opens with do");
    if ((c->new_def || is_test) && !advance(c)) // the body opens with do (RFC-0049)
        return false;
    char text[72];
    if (!sig_text(c, &w->sig, text, sizeof text))
        return syntax(c, "the signature is longer than 71 bytes");
    if (c->redefining) { // the code that calls the word was checked against this signature
        c->redefining = false;
        c->redefine_new = c->def_index;
        if (__builtin_strcmp(c->st->words[c->redefine_old].signature, text) != 0) {
            // another signature: this word takes the name; the old one keeps its code, and the
            // words compiled before keep calling it (as Forth does)
            if (!vec_own(c, &c->words, sizeof(wordsym), PNX_SYM_WORDS))
                return false;
            uint8_t *hidden = arena_alloc(c, 31);
            if (!hidden)
                return false;
            const uint32_t len = c->old_name.length < 30 ? c->old_name.length : 30;
            hidden[0] = '(';
            __builtin_memcpy(hidden + 1, c->old_name.text, len);
            wordsym *all = c->words.ptr;
            all[c->redefine_old].name = (name){hidden, len + 1};
            all[c->def_index].name = c->old_name;
            n = c->old_name;
            c->renames = true;
            w = all + c->def_index;
        }
    }
    fwd *ahead = is_test ? NULL : find_fwd(c, n, NULL);
    if (ahead && inl)
        return syntax(c, "an inline procedure has no forward declaration: it is defined before it is called");
    const uint32_t body_first = c->tok.start, body_line = c->tok.line, body_from = c->tok.start - (c->tok.column - 1);
    if (ahead) { // the definition a forward declaration promised
        char promised[72];
        if (!sig_text(c, &ahead->sig, promised, sizeof promised) || __builtin_strcmp(promised, text) != 0)
            return type_error(c, "the definition has another signature than its forward declaration");
        ahead->index = c->def_index;
        if (ahead->exported)
            ((wordsym *)c->words.ptr + c->def_index)->exported = true;
    }

    fn *f = c->word_fn;
    fn_reset(f, false);
    f->own_sig = w->sig; // the word table may move while blocks inside this word are compiled
    f->sig = &f->own_sig;
    c->f = f;
    if (!bind_inputs(c, &f->own_sig))
        return false;

    c->inl_def = inl ? c->def_index : NONE; // its body is checked as a procedure's (RFC-0063)
    while (!(is_word(c, PNX_KW_end) && f->n_blocks == 0)) {
        if (c->tok.kind == PNX_T_END)
            return syntax(c, "the definition is not closed by end");
        if (!body_token(c))
            return false;
    }
    c->inl_def = NONE;
    if (inl && !inline_keep_text(c, c->def_index, body_from, body_first, body_line, c->tok.start + c->tok.length))
        return false;
    if (c->see)
        see_line(c, 0); // the last line of the body
    if (!f->dead && !emit_return(c))
        return false;
    if (!finish_word(c, f, c->def_index))
        return false;
    c->f = c->top_fn;
    return advance(c);
}

static bool open_module(comp *c, name n, name prefix, uint32_t *at);

static bool use_module(comp *c) {
    if (c->data_only)
        return syntax(c, "a data source defines no procedures and uses no modules");
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return syntax(c, "use is followed by the name of a module");
    const name n = tok_name(c);
    bool known = standard_module(n) != 0; // standard modules: part of the language
    if (known && !pnx_module_built(standard_module(n))) { // left out of this build (D0122)
        static char why[80];
        __builtin_memcpy(why, n.text, n.length);
        __builtin_memcpy(why + n.length, " is not in this build of the library", sizeof " is not in this build of the library");
        return error(c, PINAX_ERR_NOT_FOUND, why);
    }
    for (uint32_t k = 0; !known && k < c->st->n_hosts; ++k)
        known = name_eq(cname(c->st->hosts[k].module), n);
    if (!known && source_module(c, n) == NONE)
        return error(c, PINAX_ERR_NOT_FOUND, name_is(n, "strings") || name_is(n, "format")
                                                 ? "the standard modules are named str and fmt"
                                                 : "no module of this name is registered or loaded");
    if (!advance(c))
        return false;
    name prefix = n;
    if (is_word(c, PNX_KW_as)) { // use rex as rx : the source writes rx.match
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_NAME)
            return syntax(c, "as is followed by the name the module gets here: use rex as rx");
        prefix = tok_name(c);
        if (!advance(c))
            return false;
    }
    if (c->tok.kind != PNX_T_DOT)
        return syntax(c, "use ends with a period: use io .");
    if (!advance(c)) // use NAME [as NAME] . (RFC-0049)
        return false;
    return open_module(c, n, prefix, NULL);
}

// Opens module `n` under `prefix` (use, set_order); `at` gets its number in modules[].
static bool open_module(comp *c, name n, name prefix, uint32_t *at) {
    name other;
    for (uint32_t k = 0; k < c->n_modules; ++k) {
        if (name_eq(c->modules[k], prefix)) {
            other = c->module_real[k];
            if (!name_eq(other, n))
                return type_error(c, "this name already stands for another module");
            if (at)
                *at = k;
            return true;
        }
    }
    if (name_is(prefix, "err") || find_record_any(c, prefix) != NONE)
        return type_error(c, "this name is already the first part of other paths (err, or a record)");
    if (c->n_modules == MAX_MODULES)
        return syntax(c, "too many modules in use");
    if (at)
        *at = c->n_modules;
    c->modules[c->n_modules] = prefix;
    c->module_real[c->n_modules++] = n;
    return true;
}

// set_order (io, str) : the modules a bare name is looked for in, left to right, after the
// source's own names and the core (RFC-0040 part C, RFC-0041). `set_order ()` empties it;
// `get_order` inside the parentheses stands for the order as it is, and a module it brings
// again keeps its first place. It replaces the order from here on; a session keeps it for the
// lines after.
static bool set_order(comp *c) {
    if (c->data_only)
        return syntax(c, "a data source defines no procedures and uses no modules");
    if (c->top_fn->n_blocks)
        return syntax(c, "set_order stands at the top level, outside definitions and blocks");
    if (!advance(c))
        return false;
    if (c->tok.kind == PNX_T_LPAREN)
        return syntax(c, "set_order is written set_order io str . : no parentheses, no commas, ended by a period");
    const bool open = c->tok.kind != PNX_T_LPAREN; // set_order io str . (RFC-0049)
    if (!open && !advance(c))
        return false;
    const pnx_token_kind close = open ? PNX_T_DOT : PNX_T_RPAREN;
    uint8_t  order[16];
    bool     named[16]; // written by name, not brought by get_order
    uint32_t n_order = 0;
    while (c->tok.kind != close) {
        const bool all = c->tok.kind == PNX_T_RESERVED && c->tok.word == PNX_KW_get_order;
        if (!all && c->tok.kind != PNX_T_NAME)
            return syntax(c, "set_order names modules, separated by spaces and ended by a period: set_order io str .");
        uint8_t  bring[16];
        uint32_t n_bring = 0;
        if (all) {
            __builtin_memcpy(bring, c->search, c->n_search);
            n_bring = c->n_search;
        } else {
            const name n = tok_name(c);
            bool known = standard_module(n) != 0;
            for (uint32_t k = 0; !known && k < c->st->n_hosts; ++k)
                known = name_eq(cname(c->st->hosts[k].module), n);
            if (!known && source_module(c, n) == NONE)
                return error(c, PINAX_ERR_NOT_FOUND, "no module of this name is registered or loaded");
            uint32_t at;
            if (!open_module(c, n, n, &at))
                return false;
            bring[n_bring++] = (uint8_t)at;
        }
        for (uint32_t j = 0; j < n_bring; ++j) {
            uint32_t k = 0;
            while (k < n_order && order[k] != bring[j])
                ++k;
            if (k < n_order) { // already in the order: it keeps its first place
                if (!all && named[k])
                    return type_error(c, "this module is named twice in the order");
                continue;
            }
            if (n_order == sizeof order)
                return syntax(c, "an order names at most 16 modules");
            named[n_order] = !all;
            order[n_order++] = bring[j];
        }
        if (!advance(c))
            return false;
        if (c->tok.kind == PNX_T_COMMA && !advance(c))
            return false;
        else if (c->tok.kind != close && c->tok.kind != PNX_T_NAME &&
                 !(c->tok.kind == PNX_T_RESERVED && c->tok.word == PNX_KW_get_order))
            return syntax(c, "set_order names modules, separated by spaces and ended by a period: set_order io str .");
    }
    __builtin_memcpy(c->search, order, n_order);
    c->n_search = (uint8_t)n_order;
    return advance(c);
}

// get_order alone : tells the order as tool output (line 0 of the diagnostics), written as
// set_order takes it: "order: (io, str)". It changes nothing (RFC-0041).
static bool get_order(comp *c) {
    if (c->top_fn->n_blocks)
        return syntax(c, "get_order stands at the top level, or inside set_order");
    if (c->st->diag) {
        char   text[16 * 33 + 16] = "order: (";
        size_t n                  = 8;
        for (uint32_t k = 0; k < c->n_search; ++k) {
            const name m = c->modules[c->search[k]];
            if (k) {
                text[n++] = ',';
                text[n++] = ' ';
            }
            __builtin_memcpy(text + n, m.text, m.length);
            n += m.length;
        }
        text[n++] = ')';
        text[n]   = 0;
        const pinax_str file    = {(const unsigned char *)c->file, __builtin_strlen(c->file)};
        const pinax_str message = {(const unsigned char *)text, n};
        PNX_CALL_OUT(c->st, PNX_CB_DIAG, c->st->diag(c->st->diag_user, file, 0, 0, message));
    }
    return advance(c);
}

// extern NAME ( effect ) from "lib" [as LOCAL] : a C function, called as RFC-0015 section 4.3
// says. With `as`, the script calls it LOCAL; then NAME may be any C name, a reserved or core
// word among them (`extern drop (...) from "c" as c_drop`), or a quoted name for one the lexer
// would not read as a name (`extern "note" (...) from "c" as c_note`).
static bool declare_extern(comp *c) {
    if (!advance(c))
        return false;
    const bool quoted = c->tok.kind == PNX_T_STRING;
    if (c->tok.kind != PNX_T_NAME && c->tok.kind != PNX_T_RESERVED && !quoted)
        return syntax(c, "extern names the function: extern name (effect) from \"library\" [as name]");
    if (quoted && (c->tok.body_length == 0 || c->tok.escapes))
        return syntax(c, "a quoted C function name is plain bytes");
    const name symbol = quoted ? (name){c->lx->source + c->tok.body, c->tok.body_length} : tok_name(c);
    const pnx_token at    = c->tok;
    if (symbol.length > 31)
        return syntax(c, "a C function name is at most 31 bytes long");
    sig s;
    c->cstr_mask = 0;
    c->in_extern = true;
    char text[72];
    bool open = false; // extern NAME signature from "lib" [as NAME] end (RFC-0049)
    const bool ok = advance(c) && (c->tok.kind != PNX_T_LPAREN || syntax(c, "extern is written extern NAME parameters from \"lib\" end")) &&
                    ((open = true), parse_sig(c, &s, PNX_KW_from)) &&
                    (sig_text(c, &s, text, sizeof text) || syntax(c, "the signature is longer than 71 bytes"));
    c->in_extern = false;
    if (!ok)
        return false;
    if (!is_word(c, PNX_KW_from) || !advance(c) || (c->tok.kind != PNX_T_STRING && c->tok.kind != PNX_T_RAW))
        return c->err == PINAX_OK ? syntax(c, "extern ends with the library: from \"name\"") : false;
    if (c->tok.body_length == 0 || c->tok.body_length > 14 || c->tok.escapes)
        return syntax(c, "the library name is 1 to 14 plain bytes");
    char module[16] = "@", word[32] = {0};
    __builtin_memcpy(module + 1, c->lx->source + c->tok.body, c->tok.body_length);
    __builtin_memcpy(word, symbol.text, symbol.length);
    if (!advance(c))
        return false;
    name n = symbol;
    pnx_token named = at;
    if (is_word(c, PNX_KW_as)) {
        if (!advance(c) || c->tok.kind != PNX_T_NAME)
            return c->err == PINAX_OK ? syntax(c, "`as` is followed by the name the script calls the function") : false;
        n = tok_name(c);
        named = c->tok;
        if (!advance(c))
            return false;
    } else if (at.kind != PNX_T_NAME) {
        return error_at(c, PINAX_ERR_SYNTAX, at.line, at.column,
                        "this C function has the name of a reserved word: give it another with `as`");
    }
    if (name_is_global(c, n))
        return error_at(c, PINAX_ERR_TYPE, named.line, named.column,
                        n.text == symbol.text ? "this name is already defined: give the function another with `as`"
                                              : "this name is already defined");
    if (n.length > 31)
        return error_at(c, PINAX_ERR_SYNTAX, named.line, named.column, "a procedure name is at most 31 bytes long");
    uint32_t host;
    const pinax_err err = pnx_extern_link(c->st, module, word, text, &host);
    if (err != PINAX_OK)
        return error_at(c, err, at.line, at.column, c->st->error_text);
    externsym *slot = vec_push(c, &c->externs, sizeof(externsym));
    if (!slot)
        return false;
    *slot = (externsym){.name = n, .host = host};
    if (open) {
        if (!is_word(c, PNX_KW_end))
            return syntax(c, "extern ends with end");
        return advance(c);
    }
    return true;
}

static bool declared_size(comp *c, uint32_t *out);
static bool declared_size_one(comp *c, uint32_t *out);
static bool declared_capacity(comp *c, name decl, uint32_t *out);
static bool declared_capacity_one(comp *c, name decl, uint32_t *out);

// tasks NAME count [depth [region]] [apart] : a set of tasks (RFC-0005). Each has its own registers
// for `depth` levels of calls and its own `region` bytes for the strings it builds. `apart`: a
// fault in one of them ends that task only (RFC-0029 P-L1).
static bool declare_tasks(comp *c) {
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, "the declaration is: tasks name count");
    globalsym g = {.name = tok_name(c), .kind = GK_TASKS, .record = NONE, .table = 16, .key = 1024};
    if (name_is_global(c, g.name))
        return defined_twice(c, g.name);
    if (g.name.length > 31)
        return syntax(c, "a global name is at most 31 bytes long");
    if (!advance(c) || !declared_capacity_one(c, g.name, &g.capacity))
        return false;
    if (c->tok.kind == PNX_T_INT) { // the call depth of a task
        if (c->tok.integer < 1 || c->tok.integer > 4096)
            return syntax(c, "the call depth of a task is 1 to 4096");
        g.table = (uint32_t)c->tok.integer;
        if (!advance(c))
            return false;
        if (c->tok.kind == PNX_T_INT) { // the bytes of its region
            if (c->tok.integer < 0 || c->tok.integer > (1 << 24))
                return syntax(c, "the region of a task is at most 16 MiB");
            g.key = (uint32_t)c->tok.integer;
            if (!advance(c))
                return false;
            if (c->tok.kind == PNX_T_INT) { // its turn limit (RFC-0029 P-L3)
                if (c->tok.integer < 1)
                    return syntax(c, "the turn limit of a task is at least 1");
                g.turns = (uint64_t)c->tok.integer;
                if (!advance(c))
                    return false;
            }
        }
    }
    if (c->tok.kind == PNX_T_NAME && name_eq(tok_name(c), cname("apart"))) { // a word only in this place
        g.key |= PNX_TASKS_APART;
        if (!advance(c))
            return false;
    }
    if (g.capacity > 4096)
        return syntax(c, "a set holds at most 4096 tasks");
    if (c->globals.n >= REF_GLOBAL)
        return syntax(c, "too many globals");
    globalsym *slot = vec_push(c, &c->globals, sizeof(globalsym));
    if (!slot)
        return false;
    g.type = row_type((uint32_t)(slot - (globalsym *)c->globals.ptr));
    *slot = g;
    return true;
}

// A constant expression (RFC-0057): integer literals, the names of int consts and the pure integer words add sub mul div mod neg abs
// min max shl shr bit_and bit_or bit_xor, in the order of the stack words, over the tokens that stand on the line of the first one.
// It is worked out here, once, with a stack of 16: the declaration sees a literal, so the proofs, the exported code and the image do.
// An overflow, a division by zero or a shift outside 0 to 63 is a load error at the word. Leaves the token after the expression
// current; `*count` is the number of tokens read. The first token must be an integer literal or the name of an int const.
static bool const_expr(comp *c, int64_t *out, uint32_t *count) {
    int64_t       stack[16];
    uint32_t      n = 0, tokens = 0;
    const uint32_t line = c->tok.line, column = c->tok.column;
    for (;;) {
        if (tokens && c->tok.line != line)
            break;
        int64_t value = 0;
        bool    push = false;
        if (c->tok.kind == PNX_T_INT) {
            value = c->tok.integer;
            push = true;
        } else if (c->tok.kind == PNX_T_NAME) {
            const name word = tok_name(c);
            const constant *k = find_const(c, word);
            if (k && k->type == TY_INT) {
                value = k->value;
                push = true;
            } else if (name_is(word, "neg") || name_is(word, "abs")) {
                if (!n)
                    return syntax(c, "a constant expression: neg and abs take one value");
                if (stack[n - 1] == INT64_MIN)
                    return type_error(c, "the constant expression overflows");
                if (name_is(word, "neg") || stack[n - 1] < 0)
                    stack[n - 1] = -stack[n - 1];
            } else if (name_is(word, "add") || name_is(word, "sub") || name_is(word, "mul") || name_is(word, "div") ||
                       name_is(word, "mod") || name_is(word, "min") || name_is(word, "max") || name_is(word, "shl") ||
                       name_is(word, "shr") || name_is(word, "bit_and") || name_is(word, "bit_or") ||
                       name_is(word, "bit_xor")) {
                if (n < 2)
                    return syntax(c, "a constant expression: this word takes two values, written before it");
                const int64_t b = stack[--n], a = stack[n - 1];
                int64_t       r = 0;
                bool          bad = false;
                if (name_is(word, "add"))
                    bad = __builtin_add_overflow(a, b, &r);
                else if (name_is(word, "sub"))
                    bad = __builtin_sub_overflow(a, b, &r);
                else if (name_is(word, "mul"))
                    bad = __builtin_mul_overflow(a, b, &r);
                else if (name_is(word, "div") || name_is(word, "mod")) {
                    if (b == 0)
                        return type_error(c, "the constant expression divides by zero");
                    if (a == INT64_MIN && b == -1)
                        bad = true;
                    else
                        r = name_is(word, "div") ? a / b : a % b;
                } else if (name_is(word, "min"))
                    r = a < b ? a : b;
                else if (name_is(word, "max"))
                    r = a > b ? a : b;
                else if (name_is(word, "shl") || name_is(word, "shr")) {
                    if (b < 0 || b > 63)
                        return type_error(c, "the constant expression shifts by 0 to 63 places");
                    if (name_is(word, "shl")) {
                        r = (int64_t)((uint64_t)a << b);
                        bad = a < 0 || (r >> b) != a;
                    } else {
                        r = a >> b;
                    }
                } else if (name_is(word, "bit_and"))
                    r = a & b;
                else if (name_is(word, "bit_or"))
                    r = a | b;
                else
                    r = a ^ b;
                if (bad)
                    return type_error(c, "the constant expression overflows");
                stack[n - 1] = r;
            } else {
                break; // another name: the expression ends
            }
        } else {
            break;
        }
        if (push) {
            if (n == 16)
                return syntax(c, "a constant expression holds at most 16 values at once");
            stack[n++] = value;
        }
        ++tokens;
        if (!advance(c))
            return false;
    }
    if (n != 1)
        return error_at(c, PINAX_ERR_SYNTAX, line, column,
                        n ? "a constant expression leaves one int, and more are left: write the operations after the values"
                          : "a size or a const value is an int expression");
    *out = stack[0];
    c->expr_line = line;
    c->expr_column = column;
    if (count)
        *count = tokens;
    return true;
}

// const NAME literal
static bool declare_const(comp *c) {
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, "const is followed by a name and a literal");
    constant k = {.name = tok_name(c)};
    if (name_is_global(c, k.name))
        return defined_twice(c, k.name);
    if (!advance(c))
        return false;
    const name value = tok_name(c);
    const constant *other;
    if (c->tok.kind == PNX_T_INT || (c->tok.kind == PNX_T_NAME && (other = find_const(c, value)) && other->type == TY_INT)) {
        int64_t result;
        if (!const_expr(c, &result, NULL)) // RFC-0057: a literal, an int const, or an expression of them on this line
            return false;
        k.type = TY_INT;
        k.value = result;
        constant *slot = vec_push(c, &c->consts, sizeof(constant));
        if (!slot)
            return false;
        *slot = k;
        return true;
    }
    switch (c->tok.kind) {
    case PNX_T_INT:
    case PNX_T_CHAR:
        k.type = c->tok.kind == PNX_T_CHAR ? char_type(c, &c->tok) : TY_INT;
        k.value = c->tok.integer;
        break;
    case PNX_T_FLOAT: // const half 0.5e0 : the bits of the double (D0112)
        k.type = TY_FLOAT;
        __builtin_memcpy(&k.value, &c->tok.real, 8);
        break;
    case PNX_T_STRING:
    case PNX_T_RAW:
    case PNX_T_TEXT: {
        uint32_t index;
        if (!add_string(c, &c->tok, &index))
            return false;
        k.type = TY_STR;
        k.value = index;
        break;
    }
    case PNX_T_NAME:
        other = find_const(c, value);
        if (!other)
            return type_error(c, "the value of a const is a literal or another const");
        k.type = other->type;
        k.value = other->value;
        break;
    case PNX_T_PATH:
        if (value.length > 4 && __builtin_memcmp(value.text, "err.", 4) == 0 &&
            err_constant((name){value.text + 4, value.length - 4}, &k.value)) {
            k.type = TY_ERR;
            break;
        }
        return type_error(c, "the value of a const is a literal or another const");
    case PNX_T_RESERVED:
        if (c->tok.word == PNX_KW_true || c->tok.word == PNX_KW_false) {
            k.type = TY_BOOL;
            k.value = c->tok.word == PNX_KW_true;
            break;
        }
        return syntax(c, "the value of a const is a literal");
    default: return syntax(c, "the value of a const is a literal");
    }
    constant *slot = vec_push(c, &c->consts, sizeof(constant));
    if (!slot)
        return false;
    *slot = k;
    return advance(c);
}

// err NAME : a failure code of this module (RFC-0037), numbered on from those the state has; its
// name goes into the string bytes, for err_text and the host
static bool declare_err(comp *c) {
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, "err is followed by the name of a new failure code");
    constant k = {.name = tok_name(c), .type = TY_ERR};
    if (name_is_global(c, k.name))
        return defined_twice(c, k.name);
    if (k.name.length > 31)
        return syntax(c, "the name of a failure code is at most 31 bytes long");
    if (c->base_errs + c->errs.n >= PNX_MAX_ERRS)
        return type_error(c, "a state declares at most 1024 failure codes");
    const uint32_t offset = c->strbytes.n;
    for (uint32_t i = 0; i < k.name.length; ++i) {
        uint8_t *byte = vec_push(c, &c->strbytes, 1);
        if (!byte)
            return false;
        *byte = (uint8_t)k.name.text[i];
    }
    pnx_sconst *named = vec_push(c, &c->errs, sizeof(pnx_sconst));
    if (!named)
        return false;
    *named = (pnx_sconst){c->base_strbytes + offset, k.name.length};
    k.value = PNX_ERR_DECLARED + c->base_errs + c->errs.n - 1;
    constant *slot = vec_push(c, &c->consts, sizeof(constant));
    if (!slot)
        return false;
    *slot = k;
    return advance(c);
}

static bool declared_size(comp *c, uint32_t *out);

// ( N ) after `str` in a declaration.
static bool str_capacity(comp *c, uint8_t *out) {
    uint32_t n;
    if (c->tok.kind == PNX_T_INT || (c->tok.kind == PNX_T_NAME && find_const(c, tok_name(c)) &&
                                     find_const(c, tok_name(c))->type == TY_INT)) { // str 32 (RFC-0049)
        if (!declared_size_one(c, &n))
            return false;
        if (n > 255)
            return type_error(c, "str N holds at most 255 bytes for now");
        *out = (uint8_t)n;
        return true;
    }
    return type_error(c, "stored text is written str N, N the size in bytes; a str view lives only in locals, arguments and results");
    if (c->tok.kind != PNX_T_LPAREN)
        return type_error(c, "stored text is str N; a str view lives only in locals, arguments and results");
    if (!advance(c) || !declared_size_one(c, &n))
        return false;
    if (c->tok.kind != PNX_T_RPAREN)
        return syntax(c, "str(N) is closed by )");
    if (n > 255)
        return type_error(c, "str(N) holds at most 255 bytes for now");
    *out = (uint8_t)n;
    return advance(c);
}

// global NAME type : a scalar, zero at the start
static bool declare_global(comp *c) {
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, "global is followed by a name and a type");
    globalsym g = {.name = tok_name(c), .kind = GK_SCALAR, .capacity = 1, .record = NONE};
    if (name_is_global(c, g.name))
        return defined_twice(c, g.name);
    if (g.name.length > 31)
        return syntax(c, "a global name is at most 31 bytes long");
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return syntax(c, "global is followed by a name and a type");
    g.record = NONE;
    g.type = type_of_name(c, tok_name(c));
    const bool dec = name_is(tok_name(c), "dec");
    if (!advance(c) || (dec && !dec_scale(c, &g.type)))
        return false;
    if (g.type == TY_STR) {
        if (!str_capacity(c, &g.strcap))
            return false;
    } else if (g.type == TY_NONE || bank_of(g.type) != BANK_I || g.type == TY_MARK) { // a proc type is fine: the number plus one, 0 none (RFC-0055)
        return type_error(c, "this type is not known, or not supported for a global yet");
    }
    if (c->globals.n >= REF_GLOBAL)
        return syntax(c, "too many globals");
    globalsym *slot = vec_push(c, &c->globals, sizeof(globalsym));
    if (!slot)
        return false;
    *slot = g;
    return true;
}

// A size in a declaration: an integer literal or the name of an int const.
// The capacity of the declaration `decl`: a size, or `host` for the number the host gave
// (pinax_capacity, RFC-0029 P-L2), by the name "decl" in the first source and "module.decl" in any.
static bool declared_capacity_with(comp *c, name decl, uint32_t *out, bool one) {
    if (c->tok.kind != PNX_T_NAME || !name_eq(tok_name(c), cname("host"))) // a word only in this place
        return one ? declared_size_one(c, out) : declared_size(c, out);
    const name self = ((const name *)c->srcmods.ptr)[c->module];
    for (uint32_t k = 0; k < c->st->n_capacities; ++k) {
        const struct pnx_capacity *e = &c->st->capacities[k];
        const name given = cname(e->name);
        const bool plain = c->module == 0 && name_eq(given, decl);
        const bool full = given.length == self.length + 1 + decl.length && self.length &&
                          __builtin_memcmp(given.text, self.text, self.length) == 0 && given.text[self.length] == '.' &&
                          __builtin_memcmp(given.text + self.length + 1, decl.text, decl.length) == 0;
        if (plain || full) {
            *out = e->value;
            return advance(c);
        }
    }
    const name parts[] = {cname("the host gave no capacity for "), c->module ? self : cname(""),
                          cname(c->module ? "." : ""), decl, cname(" (pinax_capacity)")};
    uint32_t at = 0;
    for (uint32_t k = 0; k < sizeof parts / sizeof parts[0]; ++k)
        for (uint32_t i = 0; i < parts[k].length && at + 1 < sizeof c->note; ++i)
            c->note[at++] = (char)parts[k].text[i];
    c->note[at] = 0;
    return syntax(c, c->note);
}

static bool declared_capacity(comp *c, name decl, uint32_t *out) { return declared_capacity_with(c, decl, out, false); }
static bool declared_capacity_one(comp *c, name decl, uint32_t *out) { return declared_capacity_with(c, decl, out, true); }

// One token: a literal or the name of an int const, where more numbers may follow on the line (str N, tasks).
static bool declared_size_one(comp *c, uint32_t *out) {
    int64_t n;
    if (c->tok.kind == PNX_T_INT) {
        n = c->tok.integer;
    } else if (c->tok.kind == PNX_T_NAME && find_const(c, tok_name(c)) && find_const(c, tok_name(c))->type == TY_INT) {
        n = find_const(c, tok_name(c))->value;
    } else {
        return syntax(c, "a size is an integer literal, the name of an int const, or an expression of them (RFC-0057)");
    }
    if (n < 1 || n > 0x7fffffff)
        return type_error(c, "a size is at least 1 and fits in 31 bits");
    *out = (uint32_t)n;
    return advance(c);
}

// The last size of a declaration: a literal, an int const, or a constant expression of them on the line (RFC-0057).
static bool declared_size(comp *c, uint32_t *out) {
    if (c->tok.kind != PNX_T_INT && !(c->tok.kind == PNX_T_NAME && find_const(c, tok_name(c)) && find_const(c, tok_name(c))->type == TY_INT))
        return declared_size_one(c, out); // the message
    int64_t n;
    if (!const_expr(c, &n, NULL))
        return false;
    if (n < 1 || n > 0x7fffffff)
        return error_at(c, PINAX_ERR_TYPE, c->expr_line, c->expr_column, "a size is at least 1 and fits in 31 bits");
    *out = (uint32_t)n;
    return true;
}

// array NAME type size        list NAME type size
// The type is a basic type (cells of 64 bits) or the name of a record (a table of rows).
static bool declare_collection(comp *c, uint8_t kind) {
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, "the declaration is: array name type size");
    globalsym g = {.name = tok_name(c), .kind = kind, .record = NONE};
    const uint32_t announced = find_global(c, g.name);
    globalsym     *slot = NULL;
    if (announced != NONE && ((globalsym *)c->globals.ptr + announced)->forward) {
        slot = (globalsym *)c->globals.ptr + announced;
        if (slot->kind != kind)
            return type_error(c, "this name was announced by forward as another kind of table");
    } else if (name_is_global(c, g.name)) {
        return defined_twice(c, g.name);
    }
    if (g.name.length > 31)
        return syntax(c, "a global name is at most 31 bytes long");
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return syntax(c, "the declaration is: array name type size");
    g.record = find_record_any(c, tok_name(c));
    g.type = basic_type(tok_name(c));
    const bool dec = g.record == NONE && name_is(tok_name(c), "dec");
    if (dec)
        g.type = TY_DEC; // the scale follows
    if (g.record == NONE && g.type == TY_NONE && !dec && kind != GK_POOL && is_block(type_of_name(c, tok_name(c))))
        g.type = type_of_name(c, tok_name(c)); // a declared proc type: the cells hold procedure values, 0 none (RFC-0055)
    if (g.record == NONE && g.type == TY_NONE && !dec && kind != GK_POOL) {
        // the name of a table: the cells are its rows, its number plus one each, 0 for none (RFC-0031)
        const uint32_t table = find_global(c, tok_name(c));
        const globalsym *t = table != NONE ? gsym(c, table) : NULL;
        if (t && t->kind != GK_SCALAR && t->kind != GK_TASKS && (t->forward || t->record != NONE))
            g.type = row_type(table);
    }
    if (g.record == NONE && g.type != TY_INT && g.type != TY_FLOAT && g.type != TY_BOOL && g.type != TY_ERR && g.type != TY_STR && !dec &&
        !is_narrow(g.type) && !is_row(g.type) && !is_block(g.type))
        return type_error(c, "the cells are int, float, bool, err, dec(N), str(N), a narrow integer type, a record or the rows of a table; other types are not supported yet");
    if (slot && g.record == NONE)
        return type_error(c, "a table announced by forward holds a record");
    if (kind == GK_QUEUE && (g.record != NONE || g.type == TY_STR || is_row(g.type)))
        return type_error(c, "a queue holds int, bool, err, dec(N) or narrow integer values");
    if (kind == GK_POOL && g.record == NONE)
        return type_error(c, "a pool holds records: pool name record size");
    if (!advance(c) || (g.record == NONE && g.type == TY_STR && !str_capacity(c, &g.strcap)) ||
        (dec && !dec_scale(c, &g.type)) || !declared_capacity(c, g.name, &g.capacity))
        return false;
    if (slot) { // announced by forward: export on either line exports the table
        g.exported = slot->exported || c->exporting;
        g.module = slot->module;
    }
    if (!slot) {
        if (c->globals.n >= REF_GLOBAL)
            return syntax(c, "too many globals");
        slot = vec_push(c, &c->globals, sizeof(globalsym));
        if (!slot)
            return false;
    }
    if (g.record != NONE)
        g.type = row_type((uint32_t)(slot - (globalsym *)c->globals.ptr));
    *slot = g;
    return true;
}

// forward list NAME | forward array NAME : a table a record refers to before it is declared
static bool declare_forward(comp *c) {
    if (!advance(c))
        return false;
    if (is_word(c, PNX_KW_word)) // forward word NAME (effect), gone with RFC-0049
        return syntax(c, "forward is written forward NAME parameters gives results end");
    if (is_word(c, PNX_KW_word)) { // forward word NAME ( effect )
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_NAME)
            return name_due(c, "forward word names the word: forward word name (effect)");
        fwd ahead = {.name = tok_name(c), .index = NONE, .exported = c->exporting};
        if (name_is_global(c, ahead.name))
            return defined_twice(c, ahead.name);
        if (!advance(c) || !parse_sig(c, &ahead.sig, 0))
            return false;
        if (c->fwds.n >= 0xffffu)
            return syntax(c, "too many forward declarations");
        fwd *slot = vec_push(c, &c->fwds, sizeof(fwd));
        if (!slot)
            return false;
        *slot = ahead;
        return true;
    }
    if (c->tok.kind == PNX_T_NAME) { // forward NAME signature end (RFC-0049)
        fwd ahead = {.name = tok_name(c), .index = NONE, .exported = c->exporting};
        if (name_is_global(c, ahead.name))
            return defined_twice(c, ahead.name);
        if (!advance(c) || !parse_sig(c, &ahead.sig, PNX_KW_end))
            return false;
        if (!advance(c)) // past end
            return false;
        if (c->fwds.n >= 0xffffu)
            return syntax(c, "too many forward declarations");
        fwd *slot = vec_push(c, &c->fwds, sizeof(fwd));
        if (!slot)
            return false;
        *slot = ahead;
        return true;
    }
    if (!is_word(c, PNX_KW_list) && !is_word(c, PNX_KW_array) && !is_word(c, PNX_KW_pool))
        return syntax(c, "forward is followed by array, list, pool or word");
    globalsym g = {.kind = is_word(c, PNX_KW_array) ? GK_ARRAY : is_word(c, PNX_KW_list) ? GK_LIST : GK_POOL,
                   .forward = true, .record = NONE};
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, "forward names the table: forward list name");
    g.name = tok_name(c);
    if (name_is_global(c, g.name))
        return defined_twice(c, g.name);
    if (g.name.length > 31)
        return syntax(c, "a global name is at most 31 bytes long");
    if (c->globals.n >= REF_GLOBAL)
        return syntax(c, "too many globals");
    globalsym *slot = vec_push(c, &c->globals, sizeof(globalsym));
    if (!slot)
        return false;
    g.type = row_type(c->globals.n - 1);
    *slot = g;
    return advance(c);
}

// record NAME  { field type }  end
static bool declare_record(comp *c) {
    static const struct { const char *name; uint8_t width, bytes; } widths[] = {
        {"u8", PNX_W_U8, 1},   {"u16", PNX_W_U16, 2}, {"u32", PNX_W_U32, 4}, {"u64", PNX_W_64, 8},
        {"i8", PNX_W_I8, 1},   {"i16", PNX_W_I16, 2}, {"i32", PNX_W_I32, 4}, {"i64", PNX_W_64, 8},
        {"int", PNX_W_64, 8},
    };
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, "record is followed by the name of the record");
    record r = {.name = tok_name(c), .first = c->fields.n};
    if (name_is_global(c, r.name))
        return defined_twice(c, r.name);
    if (!advance(c))
        return false;
    while (!is_word(c, PNX_KW_end)) {
        if (is_word(c, PNX_KW_columns))
            return syntax(c, "columns is not supported by the compiler yet");
        if (is_word(c, PNX_KW_big_endian)) {
            r.big_endian = true;
            if (!advance(c))
                return false;
            continue;
        }
        if (c->tok.kind != PNX_T_NAME)
            return name_due(c, "a record is a list of fields: name type, closed by end");
        field fd = {.name = tok_name(c), .offset = (uint16_t)r.size};
        for (uint32_t k = r.first; k < c->fields.n; ++k) {
            if (name_eq(((const field *)c->fields.ptr + k)->name, fd.name))
                return type_error(c, "the record already has a field of this name");
        }
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_NAME)
            return syntax(c, "a field is a name and a type");
        const name tn = tok_name(c);
        uint32_t   bytes = 0;
        for (size_t k = 0; k < sizeof widths / sizeof widths[0]; ++k) {
            if (name_is(tn, widths[k].name)) { // u8 ... i32 read and take their own type (RFC-0025); int and i64 are int
                fd.type = name_is(tn, "int") || name_is(tn, "i64") ? TY_INT : (tid)(TY_NARROW + widths[k].width);
                fd.extra = widths[k].width;
                bytes = widths[k].bytes;
            }
        }
        if (!advance(c))
            return false;
        if (bytes) {
            // an integer of that width
        } else if (name_is(tn, "varint")) { // an int, packed in as few bytes as it needs
            fd.type = TY_INT;
            fd.extra = PNX_W_64;
            fd.varint = true;
            bytes = 8;
        } else if (name_is(tn, "bool")) {
            fd.type = TY_BOOL;
            fd.extra = PNX_W_U8;
            bytes = 1;
        } else if (name_is(tn, "float")) { // the 64 bits of a binary64, read and written as an int's (D0112)
            fd.type = TY_FLOAT;
            fd.extra = PNX_W_64;
            bytes = 8;
        } else if (name_is(tn, "dec")) { // dec(N): the scaled int, 64 bits
            if (!dec_scale(c, &fd.type))
                return false;
            fd.extra = PNX_W_64;
            bytes = 8;
        } else if (name_is(tn, "str")) { // str(N): one length byte, then N bytes
            uint32_t n;
            if (c->tok.kind == PNX_T_INT || (c->tok.kind == PNX_T_NAME && find_const(c, tok_name(c)) &&
                                             find_const(c, tok_name(c))->type == TY_INT)) { // name str 8 (RFC-0049)
                if (!declared_size_one(c, &n))
                    return false;
                if (n > 255)
                    return type_error(c, "str N fields hold at most 255 bytes for now");
            } else {
                return type_error(c, "a field holds str N, N the size in bytes; a str view lives only in locals, arguments and results");
                if (c->tok.kind != PNX_T_LPAREN)
                    return type_error(c, "a field holds str N; a str view lives only in locals, arguments and results");
                if (!advance(c) || !declared_size_one(c, &n))
                    return false;
                if (c->tok.kind != PNX_T_RPAREN)
                    return syntax(c, "str(N) is closed by )");
                if (n > 255)
                    return type_error(c, "str(N) fields hold at most 255 bytes for now");
                if (!advance(c))
                    return false;
            }
            fd.type = TY_STR;
            fd.is_str = true;
            fd.extra = (uint8_t)n;
            bytes = n + 1;
        } else if (is_block(type_of_name(c, tn))) { // a procedure value (RFC-0055): its number plus one, 0 for none; 64 bits
            fd.type = type_of_name(c, tn);
            fd.extra = PNX_W_64;
            bytes = 8;
        } else if (is_row(type_of_name(c, tn))) { // a row of that table: its number plus one, 0 for none
            fd.type = type_of_name(c, tn);
            const bool pool = gsym(c, row_global(fd.type))->kind == GK_POOL;
            fd.extra = pool ? PNX_W_64 : PNX_W_U32; // a row of a pool carries its generation
            bytes = pool ? 8 : 4;
        } else {
            return type_error(c, "this field type is not known, or not supported by the compiler yet");
        }
        r.size += bytes;
        if (r.size > 4095)
            return type_error(c, "a record is at most 4095 bytes for now");
        field *slot = vec_push(c, &c->fields, sizeof(field));
        if (!slot)
            return false;
        *slot = fd;
        ++r.count;
    }
    if (r.count == 0)
        return type_error(c, "a record has at least one field");
    record *slot = vec_push(c, &c->records, sizeof(record));
    if (!slot)
        return false;
    *slot = r;
    return advance(c);
}

// type NAME base : a type with the representation of `base` that does not mix with it
static bool declare_type(comp *c) {
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, "the declaration is: type name base");
    dtype d = {.name = tok_name(c)};
    if (name_is_global(c, d.name))
        return defined_twice(c, d.name);
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return syntax(c, "the declaration is: type name base");
    if (name_is(tok_name(c), "proc")) { // type Handler proc n int gives int end (RFC-0049)
        sig s;
        if (!advance(c) || !parse_sig(c, &s, PNX_KW_end))
            return false;
        if (!block_type(c, &s, &d.base))
            return false;
        d.alias = true;
        if (!advance(c)) // past end
            return false;
        if (c->dtypes.n >= 0x3000u)
            return syntax(c, "too many declared types");
        dtype *slot = vec_push(c, &c->dtypes, sizeof(dtype));
        if (!slot)
            return false;
        *slot = d;
        return true;
    }
    d.base = basic_type(tok_name(c));
    const bool dec = name_is(tok_name(c), "dec");
    if (!advance(c) || (dec && !dec_scale(c, &d.base)))
        return false;
    if (d.base != TY_INT && d.base != TY_STR && d.base != TY_BOOL && !is_dec(d.base) && !is_narrow(d.base))
        return type_error(c, "a declared type is made of int, bool, str, dec(N) or a narrow integer type");
    if (c->dtypes.n >= 0x3000u)
        return syntax(c, "too many declared types");
    dtype *slot = vec_push(c, &c->dtypes, sizeof(dtype));
    if (!slot)
        return false;
    *slot = d;
    return true;
}

// buffer NAME size
static bool declare_buffer(comp *c) {
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, "the declaration is: buffer name size");
    globalsym g = {.name = tok_name(c), .kind = GK_BUFFER, .record = NONE};
    if (name_is_global(c, g.name))
        return defined_twice(c, g.name);
    if (g.name.length > 31)
        return syntax(c, "a global name is at most 31 bytes long");
    if (!advance(c) || !declared_capacity(c, g.name, &g.capacity))
        return false;
    if (c->globals.n >= REF_GLOBAL)
        return syntax(c, "too many globals");
    globalsym *slot = vec_push(c, &c->globals, sizeof(globalsym));
    if (!slot)
        return false;
    *slot = g;
    return true;
}

// index NAME table record.field : finds rows of the table by that field
static bool declare_index(comp *c, bool shared) {
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME)
        return name_due(c, "the declaration is: index name table record.field");
    globalsym g = {.name = tok_name(c), .kind = GK_INDEX, .record = NONE};
    if (name_is_global(c, g.name))
        return defined_twice(c, g.name);
    if (g.name.length > 31)
        return syntax(c, "a global name is at most 31 bytes long");
    if (!advance(c))
        return false;
    g.table = c->tok.kind == PNX_T_NAME ? find_global(c, tok_name(c)) : NONE;
    const globalsym *table = g.table == NONE ? NULL : (const globalsym *)c->globals.ptr + g.table;
    if (!table || table->record == NONE || table->forward)
        return type_error(c, "an index belongs to a declared array, list or pool of records");
    if (shared && table->kind == GK_POOL) // RFC-0038: free writes the indexes over its pool
        return type_error(c, "an index over a pool is not shared, as a pool is not");
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_PATH)
        return syntax(c, "the key of an index is written record.field");
    const name path = tok_name(c);
    uint32_t dot = 0;
    while (path.text[dot] != '.')
        ++dot;
    const field *key = find_record_any(c, (name){path.text, dot}) == table->record // a record a module exports too
                           ? find_field(c, table->record, (name){path.text + dot + 1, path.length - dot - 1})
                           : NULL;
    if (!key)
        return type_error(c, "the key is a field of the record the table holds");
    if (key->type != TY_INT && key->type != TY_STR && !is_narrow(key->type)) // a narrow integer field too (RFC-0025)
        return type_error(c, "the key of an index is an integer field or a str(N) field");
    g.key = (uint32_t)(key - (const field *)c->fields.ptr);
    g.capacity = 4; // slots: a power of two, at least twice the rows
    while (g.capacity < table->capacity * 2u)
        g.capacity *= 2;
    if (c->globals.n >= REF_GLOBAL)
        return syntax(c, "too many globals");
    globalsym *slot = vec_push(c, &c->globals, sizeof(globalsym));
    if (!slot)
        return false;
    *slot = g;
    return advance(c);
}

// A literal or constant in a `row` or `assign` item. The current token is the value.
static bool item_value(comp *c, tid *type, int64_t *value) {
    const name n = tok_name(c);
    uint32_t   index;
    switch (c->tok.kind) {
    case PNX_T_INT:
    case PNX_T_CHAR:
        *type = c->tok.kind == PNX_T_CHAR ? char_type(c, &c->tok) : TY_INT;
        *value = c->tok.integer;
        return true;
    case PNX_T_FLOAT: // the bits of the double (D0112)
        *type = TY_FLOAT;
        __builtin_memcpy(value, &c->tok.real, 8);
        return true;
    case PNX_T_STRING:
    case PNX_T_RAW:
    case PNX_T_TEXT:
        if (!add_string(c, &c->tok, &index))
            return false;
        *type = TY_STR;
        *value = index;
        return true;
    case PNX_T_NAME:
        if (name_is(n, "none")) { // fits any row field
            *type = TY_NONE;
            *value = 0;
            return true;
        }
        if (find_const(c, n)) {
            *type = find_const(c, n)->type;
            *value = find_const(c, n)->value;
            return true;
        }
        return type_error(c, "a value here is a literal, the name of a const or of a row, or none");
    case PNX_T_RESERVED:
        if (c->tok.word == PNX_KW_true || c->tok.word == PNX_KW_false) {
            *type = TY_BOOL;
            *value = c->tok.word == PNX_KW_true;
            return true;
        }
        return syntax(c, "a value here is a literal or the name of a const");
    default: return syntax(c, "a value here is a literal or the name of a const");
    }
}

// The values of one row: value , value ... up to the closing parenthesis, stored field by
// field into the row in register `row` of table `gi`. The current token is the first value
// or the parenthesis; it is the parenthesis at the end.
static bool row_values(comp *c, uint32_t gi, uint32_t row, bool open) {
    const globalsym *g = (const globalsym *)c->globals.ptr + gi;
    const record *rec = (const record *)c->records.ptr + g->record;
    const uint32_t value = top_slot(c, BANK_I, 3) + 2, text = top_slot(c, BANK_S, 1);
    for (uint32_t k = 0;; ++k) {
        if (c->tok.kind == (open ? PNX_T_DOT : PNX_T_RPAREN) && k == 0)
            return true; // an empty row: all fields zero
        if (k >= rec->count)
            return type_error(c, "the row has more values than the record has fields");
        const field *fd = (const field *)c->fields.ptr + rec->first + k;
        tid     type;
        int64_t v;
        if (!item_value(c, &type, &v) || !item_narrow(c, &type, v, fd->type))
            return false;
        if (type == TY_NONE ? !is_row(fd->type) : type != fd->type)
            return type_error(c, "a value has another type than its field");
        const uint32_t where = PNX_FIELD(gi, fd->offset, fd->extra);
        if (fd->is_str) {
            if (emit(c, PNX_ABX(PNX_LOADKS, text, (uint32_t)v)) == NONE || emit(c, PNX_ABC(PNX_FSETS, text, row, 0)) == NONE ||
                emit(c, where) == NONE)
                return false;
        } else if (!load_int(c, value, v) || emit(c, PNX_ABC(PNX_FSET, value, row, 0)) == NONE || emit(c, where) == NONE) {
            return false;
        }
        if (!advance(c))
            return false;
        if (open) { // row LIST values . : no commas (RFC-0049)
            if (c->tok.kind == PNX_T_DOT)
                return true;
            if (c->tok.kind == PNX_T_COMMA && !advance(c))
                return false;
            continue;
        }
        if (c->tok.kind == PNX_T_RPAREN)
            return true;
        if (c->tok.kind != PNX_T_COMMA)
            return syntax(c, "values are separated by commas");
        if (!advance(c))
            return false;
    }
}

// row LIST [ NAME ] ( value , ... ) : adds a row when the source is loaded. With a name, the
// name becomes a constant for that row.
static bool row_item(comp *c) {
    fn *f = c->f;
    if (f->dead)
        return syntax(c, "this code cannot be reached: the code before it always leaves");
    if (!advance(c))
        return false;
    const uint32_t gi = c->tok.kind == PNX_T_NAME ? find_global(c, tok_name(c)) : NONE;
    if (gi != NONE && gi < c->sym_base[PNX_SYM_GLOBALS] && !vec_own(c, &c->globals, sizeof(globalsym), PNX_SYM_GLOBALS))
        return false; // it counts the rows of a list an earlier load declared
    globalsym *g = gi == NONE ? NULL : (globalsym *)c->globals.ptr + gi;
    if (!g || g->kind != GK_LIST || g->forward)
        return type_error(c, "row adds to a declared list: row name (values)");
    if (!advance(c))
        return false;
    name row_name = {0};
    bool open = false; // row LIST [as NAME] values . (RFC-0049)
    bool named = false;
    if (is_word(c, PNX_KW_as)) {
        named = open = true;
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_NAME)
            return name_due(c, "as is followed by the name of the row: row list as name values .");
    } else if (c->tok.kind == PNX_T_NAME) {
        pnx_lexer lx = *c->lx;
        pnx_token t;
        if (!pnx_lex_next(&lx, &t))
            return error_at(c, PINAX_ERR_SYNTAX, lx.error_line, lx.error_column, lx.error);
        if (t.kind == PNX_T_LPAREN)
            return syntax(c, "a row is written row list values . : no parentheses, no commas; its name goes after as");
        named = false;
        open = true;
    } else if (c->tok.kind == PNX_T_LPAREN) {
        return syntax(c, "a row is written row list values . : no parentheses, no commas");
    } else {
        open = true;
    }
    if (named) {
        row_name = tok_name(c);
        if (g->record == NONE)
            return type_error(c, "only a row of a record has a name");
        if (name_is_global(c, row_name))
            return defined_twice(c, row_name);
        if (!advance(c))
            return false;
    }
    if (!open) {
        if (c->tok.kind != PNX_T_LPAREN)
            return syntax(c, "the values of a row are in parentheses");
        if (!advance(c))
            return false;
    }
    const pnx_token_kind close = open ? PNX_T_DOT : PNX_T_RPAREN;
    if (g->rows == g->capacity)
        return type_error(c, "the list has no room for this row");
    const uint32_t row = top_slot(c, BANK_I, 2), value = row + 1;
    uint32_t       full = NONE, ok = NONE;
    if (g->record == NONE) { // a list of values: one value, pushed
        tid     type;
        int64_t v;
        if (!item_value(c, &type, &v) || !item_narrow(c, &type, v, g->type))
            return false;
        if (type != g->type)
            return type_error(c, "the value has another type than the cells of the list");
        if (g->strcap) { // a new cell, then the text; the two jumps below belong to the ADDROW
            const uint32_t text = top_slot(c, BANK_S, 1);
            uint32_t       bad = NONE, fine = NONE;
            if (emit(c, PNX_ABX(PNX_ADDROW, row, gi)) == NONE || !jump_later(c, &bad) || !jump_later(c, &fine))
                return false;
            land(c, &bad);
            if (emit(c, PNX_ABX(PNX_FAULT, 0, PINAX_ERR_FULL)) == NONE)
                return false;
            land(c, &fine);
            if (emit(c, PNX_ABX(PNX_LOADKS, text, (uint32_t)v)) == NONE || emit(c, PNX_ABC(PNX_FSETS, text, row, 0)) == NONE ||
                emit(c, PNX_FIELD(gi, 0, g->strcap)) == NONE || !advance(c))
                return false;
            if (c->tok.kind != close)
                return syntax(c, "a row of a list of values has one value");
            ++g->rows;
            return advance(c);
        }
        if (!load_int(c, value, v) || emit(c, PNX_ABX(PNX_LPUSH, value, gi)) == NONE)
            return false;
    } else if (emit(c, PNX_ABX(PNX_ADDROW, row, gi)) == NONE) {
        return false;
    }
    // a full list is a fault while loading
    if (!jump_later(c, &full) || !jump_later(c, &ok))
        return false;
    land(c, &full);
    if (emit(c, PNX_ABX(PNX_FAULT, 0, PINAX_ERR_FULL)) == NONE)
        return false;
    land(c, &ok);
    if (g->record == NONE) {
        if (!advance(c))
            return false;
        if (c->tok.kind != close)
            return syntax(c, "a row of a list of values has one value");
        ++g->rows;
        return advance(c);
    }
    if (row_name.length) {
        if (!load_int(c, value, (int64_t)g->rows + 1) || emit(c, PNX_ABC(PNX_JEQ, row, value, 1)) == NONE ||
            emit(c, PNX_ABX(PNX_FAULT, 0, PINAX_ERR_STATE)) == NONE)
            return false;
        constant *k = vec_push(c, &c->consts, sizeof(constant));
        if (!k)
            return false;
        *k = (constant){.name = row_name, .type = g->type, .value = (int64_t)g->rows + 1};
        g = (globalsym *)c->globals.ptr + gi;
    }
    if (!row_values(c, gi, row, open))
        return false;
    // the row enters every index of its list; a key that is there already is a fault while loading
    for (uint32_t x = 0; x < c->globals.n; ++x) {
        const globalsym *ix = (const globalsym *)c->globals.ptr + x;
        if (ix->kind != GK_INDEX || ix->table != gi)
            continue;
        uint32_t bad = NONE, fine = NONE;
        if (emit(c, PNX_ABX(PNX_IXPUT, row, x)) == NONE || !jump_later(c, &bad) || !jump_later(c, &fine))
            return false;
        land(c, &bad);
        if (emit(c, PNX_ABX(PNX_FAULT, 0, PINAX_ERR_FAILED)) == NONE)
            return false;
        land(c, &fine);
    }
    ++((globalsym *)c->globals.ptr + gi)->rows;
    f->def_at = NONE;
    return advance(c);
}

// assign NAME ( value , ... ) : fills an array from cell 0, when the source is loaded
static bool assign_item(comp *c) {
    fn *f = c->f;
    if (f->dead)
        return syntax(c, "this code cannot be reached: the code before it always leaves");
    if (!advance(c))
        return false;
    const uint32_t gi = c->tok.kind == PNX_T_NAME ? find_global(c, tok_name(c)) : NONE;
    const globalsym *g = gi == NONE ? NULL : (const globalsym *)c->globals.ptr + gi;
    if (!g || g->kind != GK_ARRAY || g->forward)
        return type_error(c, "assign fills a declared array: assign name (values)");
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_LPAREN)
        return syntax(c, "the values of assign are in parentheses");
    if (!advance(c))
        return false;
    const uint32_t value = top_slot(c, BANK_I, 2), index = value + 1;
    for (uint32_t k = 0; g->record != NONE; ++k) { // an array of records: one parenthesised row per cell
        if (c->tok.kind != PNX_T_LPAREN)
            return syntax(c, "each value of an array of records is a row in parentheses");
        if (k >= g->capacity)
            return type_error(c, "assign has more values than the array has cells");
        if (!advance(c) || !load_int(c, value, (int64_t)k + 1) || !row_values(c, gi, value, false) || !advance(c))
            return false;
        g = (const globalsym *)c->globals.ptr + gi;
        if (c->tok.kind == PNX_T_RPAREN)
            return advance(c);
        if (c->tok.kind != PNX_T_COMMA)
            return syntax(c, "values are separated by commas");
        if (!advance(c))
            return false;
    }
    for (uint32_t k = 0;; ++k) {
        tid     type;
        int64_t v = c->tok.integer;
        if (c->tok.kind == PNX_T_INT || c->tok.kind == PNX_T_CHAR) {
            type = c->tok.kind == PNX_T_CHAR ? char_type(c, &c->tok) : TY_INT;
        } else if (is_word(c, PNX_KW_true) || is_word(c, PNX_KW_false)) {
            type = TY_BOOL;
            v = is_word(c, PNX_KW_true);
        } else if (c->tok.kind == PNX_T_NAME && find_const(c, tok_name(c))) {
            type = find_const(c, tok_name(c))->type;
            v = find_const(c, tok_name(c))->value;
        } else if (c->tok.kind != PNX_T_STRING && c->tok.kind != PNX_T_RAW && c->tok.kind != PNX_T_TEXT) {
            return syntax(c, "a value of assign is a literal or the name of a const");
        }
        if (c->tok.kind == PNX_T_STRING || c->tok.kind == PNX_T_RAW || c->tok.kind == PNX_T_TEXT) {
            uint32_t at;
            if (!add_string(c, &c->tok, &at))
                return false;
            type = TY_STR;
            v = at;
        }
        if (!item_narrow(c, &type, v, g->type))
            return false;
        if (type != g->type)
            return type_error(c, "a value has another type than the cells of the array");
        if (k >= g->capacity)
            return type_error(c, "assign has more values than the array has cells");
        if (g->strcap) {
            const uint32_t text = top_slot(c, BANK_S, 1);
            if (emit(c, PNX_ABX(PNX_LOADKS, text, (uint32_t)v)) == NONE || !load_int(c, index, (int64_t)k + 1) ||
                emit(c, PNX_ABC(PNX_FSETS, text, index, 0)) == NONE || emit(c, PNX_FIELD(gi, 0, g->strcap)) == NONE)
                return false;
        } else if (!load_int(c, value, v) || !load_int(c, index, k) || emit_g(c, PNX_ASET, value, index, gi) == NONE) {
            return false;
        }
        if (!advance(c))
            return false;
        if (c->tok.kind == PNX_T_RPAREN)
            break;
        if (c->tok.kind != PNX_T_COMMA)
            return syntax(c, "values are separated by commas");
        if (!advance(c))
            return false;
    }
    return advance(c);
}
