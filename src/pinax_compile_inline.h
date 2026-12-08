// pinax_compile_inline.h - part of the compiler: inline procedures and the blocks given to them (RFC-0063 part A).
// Not a header: pinax_compile.c includes it once, in its place, so that it shares that file's
// translation unit and its static names (RFC-0059 Q8, RFC-0063 section 10).

// ---- inline procedures (RFC-0063 part A, D0136) -------------------------------------------

// An inline procedure is checked where it is defined, as a procedure whose block parameter is a
// procedure value. At each call its body is read again, from its first token, into the body of the
// caller: its parameters become locals that only the body sees, `return` goes to the end of the
// expansion and `fail` to its failure, which the caller takes with or_fail, or_else or or_return as
// after any call. `act call` reads the block written at the call in the same way, in the caller's
// names, of which it sees those its list names: `do (a, to b) ... end`, `b` also to store into.

static bool inline_head(const wordsym *w, name *in, modview *mv);
static void modview_save(const comp *c, modview *to);
static void modview_set(comp *c, const modview *from);

// The expansion that the code being compiled belongs to, when it is one of this body.
static inl_ctx *active_ctx(comp *c) {
    return c->n_ictx && c->ictx[c->n_ictx - 1].f == c->f ? &c->ictx[c->n_ictx - 1] : NULL;
}

static bool bit_of(const uint64_t set[2], uint32_t k) {
    return (set[k >> 6] >> (k & 63)) & 1u;
}

static void bit_set(uint64_t set[2], uint32_t k) {
    set[k >> 6] |= (uint64_t)1 << (k & 63);
}

// Whether local `k` is one a block's list names for reading only.
static bool local_ro(const fn *f, const local *l) {
    const uint32_t k = (uint32_t)(l - f->locals);
    return k < f->vis && bit_of(f->ro, k);
}

// A name the code of a block may not see, nor make anew: a local of the code that calls the inline
// procedure, which the block's list does not name.
static bool outside_local(comp *c, name n) {
    const inl_ctx *x = active_ctx(c);
    if (!x || x->kind != IN_BLOCK)
        return false;
    const inl_ctx *body = x - 1; // the expansion whose block this is: the view of its call, which ends
    const fn      *f = c->f;     // where the body's own locals begin
    const uint32_t at_call = f->blocks[body->mark - 1]->locals_mark;
    for (uint32_t k = 0; k < at_call && k < f->n_locals; ++k) {
        const local *l = &f->locals[k];
        if (l->name.length && name_eq(l->name, n) && !bit_of(f->cap, k) &&
            (k >= body->vis_was || bit_of(body->cap_was, k)))
            return true;
    }
    return false;
}

static bool outside_error(comp *c) {
    return error(c, PINAX_ERR_NOT_FOUND,
                 "this is a local outside the block; a block given to an inline procedure names the ones it uses: "
                 "do (n, to total) ... end");
}

// Where the error just made was found inside a body expanded here: it is told at the call that the
// code around the expansions shows, and names the procedure and the line in its body.
static void inline_error_place(comp *c) {
    if (!c->n_ictx || c->ictx[c->n_ictx - 1].kind != IN_BODY)
        return;
    uint32_t j = c->n_ictx - 1; // the outermost body of the run of bodies at the top
    while (j && c->ictx[j - 1].kind == IN_BODY)
        --j;
    const name n = ((const wordsym *)c->words.ptr + c->ictx[c->n_ictx - 1].word)->name;
    char       text[sizeof c->note], digits[12];
    size_t     at = 0, nd = 0;
    for (uint32_t i = 0; i < n.length && at < 40; ++i)
        text[at++] = (char)n.text[i];
    for (uint32_t v = c->line; nd == 0 || v; v /= 10)
        digits[nd++] = (char)('0' + v % 10);
    __builtin_memcpy(text + at, ", line ", 7);
    at += 7;
    while (nd)
        text[at++] = digits[--nd];
    text[at++] = ':';
    text[at++] = ' ';
    for (const char *m = c->message; *m && at < sizeof text - 1; ++m)
        text[at++] = *m;
    text[at] = '\0';
    __builtin_memcpy(c->note, text, at + 1);
    c->message = c->note;
    c->line = c->ictx[j].call_line;
    c->column = c->ictx[j].call_column;
}

// What the locals of the code around an expansion hold, merged into `acc` over its ways out: the
// same owned values on each, a str counted as made as late as on any (a mark as early).
static bool owns_merge(comp *c, inl_ctx *x, lstate *acc, bool *set) {
    fn            *f = c->f;
    const uint32_t count = f->blocks[x->mark - 1]->locals_mark;
    if (!*set) {
        save_owns(f, acc);
        *set = true;
        return true;
    }
    for (uint32_t k = 0; k < count; ++k) {
        local *l = &f->locals[k];
        if (l->state != acc[k].state)
            return type_error(c, "an owned value is given on one path and kept on another; every path must do the same");
        acc[k].born = merged_born(l->type, l->born, acc[k].born);
        acc[k].stale = acc[k].stale || l->stale;
    }
    return true;
}

// The stack at the end of an expansion holds what it gives: the same on every way there.
static bool inline_out(comp *c, inl_ctx *x) {
    fn *f = c->f;
    if (f->depth - x->floor != x->s.n_out)
        return type_error(c, x->kind == IN_BLOCK ? "the block must leave what its effect gives, and nothing else"
                                                 : "the stack does not hold exactly the results of the signature here");
    for (uint32_t k = 0; k < x->s.n_out; ++k) {
        const entry *e = &f->stack[x->floor + k];
        if (e->type != x->s.out[k])
            return type_error(c, x->kind == IN_BLOCK ? "the block gives another type than its effect says"
                                                     : "a result has another type than the signature says");
        if (e->owned)
            return type_error(c, "an owned value is not given by an inline procedure or its block yet");
    }
    if (!settle_all(c) || !same_owns(c, f->blocks[x->mark - 1], NULL)) // what it made and owns is given
        return false;
    const bool first = !x->out_set;
    if (first) {
        snapshot(f, &x->out);
        x->out_set = true;
    } else if (!same_stack(f, &x->out)) {
        return type_error(c, "every way to the end of the expansion leaves the same stack");
    }
    if (!emit_defers(c, x->mark))
        return false;
    bool set = !first;
    return owns_merge(c, x, x->ok_owns, &set);
}

// return in a body: to the end of its expansion. The caller marks the code after it dead.
static bool inline_return(comp *c, inl_ctx *x) {
    return inline_out(c, x) && jump_later(c, &x->ok);
}

// The failure of an expansion, with its number in register `reg` (or, with `getfail`, the failure
// just received): the defers of the expansion run, then the code goes to its failure.
static bool inline_fail(comp *c, inl_ctx *x, uint32_t reg, bool getfail) {
    fn *f = c->f;
    if (x->kind == IN_BLOCK && !x->s.fails)
        return type_error(c, "the block fails only when its effect says or fail: act block or fail end");
    if (!same_owns(c, f->blocks[x->mark - 1], NULL))
        return false;
    if (getfail ? emit(c, PNX_ABX(PNX_GETFAIL, x->err_reg, 0)) == NONE
                : reg != x->err_reg && emit(c, PNX_ABC(PNX_MOVI, x->err_reg, reg, 0)) == NONE)
        return false;
    const uint32_t depth = f->depth;
    f->depth = x->floor; // what the expansion had on the stack is dropped
    c->leaving = true;
    const bool ran = emit_defers(c, x->mark);
    c->leaving = false;
    f->depth = depth;
    return ran && owns_merge(c, x, x->fail_owns, &x->fail_set) && jump_later(c, &x->failed);
}

// A local of no name that holds the number of a failure; it ends with the scope it is made in.
static bool error_local(comp *c, uint8_t *reg) {
    fn *f = c->f;
    if (f->n_locals == MAX_LOCALS || f->nloc[BANK_I] >= SLOT0 - 1)
        return syntax(c, "too many local variables in this procedure");
    local *l = &f->locals[f->n_locals++];
    *l = (local){.type = TY_ERR, .reg = f->nloc[BANK_I]++, .drec = NONE};
    if (f->nloc[BANK_I] > f->maxloc[BANK_I])
        f->maxloc[BANK_I] = f->nloc[BANK_I];
    *reg = l->reg;
    return true;
}

// After an expansion that can fail: or_fail, or_return or or_else takes its failure, which comes by
// the jumps of `failed` with its number in `reg`. The code that succeeded is current, its results
// on the stack (`n_out` of them). Ends with the token after the guard current.
static bool inline_guard(comp *c, uint32_t *failed, uint8_t reg, uint32_t n_out, const lstate *fail_owns) {
    fn      *f = c->f;
    inl_ctx *x = active_ctx(c);
    if (c->in_defer && (is_word(c, PNX_KW_or_fail) || is_word(c, PNX_KW_or_return)))
        return syntax(c, "a defer does not leave the procedure; a failure in it is taken with or_else");
    const uint32_t after = f->depth, before = f->depth - n_out;
    entry          results[MAX_STACK];
    __builtin_memcpy(results, f->stack + before, n_out * sizeof(entry));
    const bool was_dead = f->dead;
    if (is_word(c, PNX_KW_or_fail) || is_word(c, PNX_KW_or_return)) {
        const bool returns = is_word(c, PNX_KW_or_return);
        if (returns && x && x->kind == IN_BLOCK)
            return syntax(c, "a block given to an inline procedure ends at its end or fails: it does not return");
        if (returns && !x && f->is_top)
            return syntax(c, "or_return belongs inside a definition");
        if (!returns && !x && (f->is_top || !f->sig->fails))
            return type_error(c, "or_fail passes the failure on, so this procedure needs `or fail` in its signature");
        uint32_t resume = NONE;
        if (!f->dead && !jump_later(c, &resume))
            return false;
        lstate states[MAX_LOCALS]; // the locals on the way that succeeded, given back after
        save_owns(f, states);
        land(c, failed);
        if (fail_owns) // and those on the way to the failure
            restore_owns(f, fail_owns, f->n_locals);
        f->dead = false;
        f->depth = before;
        if (returns) {
            if (x ? !inline_return(c, x) : !emit_return(c))
                return false;
        } else if (x) {
            if (!inline_fail(c, x, reg, false))
                return false;
        } else {
            c->leaving = true;
            const bool ran = emit_defers(c, 0);
            c->leaving = false;
            if (!ran || !nothing_owned(c) || emit(c, PNX_ABC(PNX_FAILR, reg, 0, 0)) == NONE)
                return false;
        }
        restore_owns(f, states, f->n_locals);
        __builtin_memcpy(f->stack + before, results, n_out * sizeof(entry));
        f->depth = after;
        f->dead = was_dead;
        land(c, &resume);
        return advance(c);
    }
    if (!is_word(c, PNX_KW_or_else))
        return type_error(c, "an inline procedure that can fail is followed by or_fail, or_return or or_else");
    // or_else [ to e ] body end : the body runs on failure and leaves what the expansion would have
    block *b = open_block(c, B_ORELSE);
    if (!b)
        return false;
    snapshot(f, &b->out);
    b->has_out = true;
    b->in.depth = (uint8_t)before;
    b->floor_mark = f->floor;
    f->depth = before;
    if (!f->dead && !jump_later(c, &b->exits))
        return false;
    land(c, failed);
    if (fail_owns) // the body of or_else begins with the locals of the way to the failure
        restore_owns(f, fail_owns, f->n_locals);
    f->dead = false;
    if (!advance(c))
        return false;
    if (is_word(c, PNX_KW_to)) {
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_NAME)
            return name_due(c, "a name for the error number is expected: or_else to e");
        const name n = tok_name(c);
        if (!name_is_free(c, n))
            return false;
        if (f->n_locals == MAX_LOCALS || f->nloc[BANK_I] >= SLOT0 - 1)
            return syntax(c, "too many local variables in this procedure");
        local *l = &f->locals[f->n_locals++];
        *l = (local){.name = n, .type = TY_ERR, .reg = f->nloc[BANK_I]++};
        if (f->nloc[BANK_I] > f->maxloc[BANK_I])
            f->maxloc[BANK_I] = f->nloc[BANK_I];
        if ((l->reg != reg && emit(c, PNX_ABC(PNX_MOVI, l->reg, reg, 0)) == NONE) || !debug_local(c, l, f->code.n))
            return false;
        return advance(c);
    }
    b->bare_else = true; // no failure code, nothing taken from below (RFC-0064 I3)
    f->floor = f->depth;
    return true;
}

static bool inline_room(comp *c) {
    if (!c->ictx && !(c->ictx = arena_alloc(c, sizeof(inl_ctx) * MAX_INL * 2)))
        return false;
    if (!c->mviews && !(c->mviews = arena_alloc(c, sizeof(modview) * MAX_INL * 2)))
        return false;
    return true;
}



// Opens an expansion: its marker block, and the names it sees.
static inl_ctx *inline_open(comp *c, uint8_t kind, uint32_t word, const sig *s, uint32_t line, uint32_t column) {
    fn *f = c->f;
    if (c->n_ictx == MAX_INL * 2) {
        error_at(c, PINAX_ERR_SYNTAX, line, column, "inline procedures and their blocks are nested too deeply");
        return NULL;
    }
    if (!open_block(c, kind == IN_BODY ? B_INLINE : B_IBLOCK))
        return NULL;
    inl_ctx *x = &c->ictx[c->n_ictx++];
    __builtin_memset(x, 0, sizeof *x);
    x->f = f;
    x->kind = kind;
    x->word = word;
    x->mark = f->n_blocks;
    x->ok = x->failed = NONE;
    x->s = *s;
    x->call_line = line;
    x->call_column = column;
    x->floor_was = f->floor;
    x->vis_was = f->vis;
    x->line_was = c->inl_line;
    x->see_was = c->see;
    c->see = false;
    __builtin_memcpy(x->cap_was, f->cap, sizeof f->cap);
    __builtin_memcpy(x->ro_was, f->ro, sizeof f->ro);
    __builtin_memcpy(x->used_was, f->used, sizeof f->used);
    f->vis = f->n_locals;
    __builtin_memset(f->cap, 0, sizeof f->cap);
    __builtin_memset(f->ro, 0, sizeof f->ro);
    __builtin_memset(f->used, 0, sizeof f->used);
    // the code of a body is recorded under the line of the call the user wrote (D1); a block's under its own
    if (kind == IN_BLOCK)
        c->inl_line = 0;
    else if (!c->inl_line)
        c->inl_line = line;
    return x;
}

// Reads tokens up to the end of the expansion's marker, from the place the lexer stands.
static bool inline_read(comp *c, inl_ctx *x) {
    fn *f = c->f;
    while (!(is_word(c, PNX_KW_end) && f->n_blocks == x->mark)) {
        if (c->tok.kind == PNX_T_END)
            return syntax(c, x->kind == IN_BLOCK ? "the block is not closed by end" : "the body is not closed by end");
        if (!body_token(c))
            return false;
    }
    return f->dead || inline_out(c, x);
}

// Closes the expansion: after it, the stack holds what it gives. `failed` and `reg` get its failure,
// and `fail_owns` (when there is a way to it) what the locals hold there.
static void inline_close(comp *c, inl_ctx *x, uint32_t *failed, uint8_t *reg, lstate *fail_owns, bool *fails) {
    fn *f = c->f;
    land(c, &x->ok);
    const uint32_t count = f->blocks[x->mark - 1]->locals_mark;
    *fails = x->fail_set;
    if (x->fail_set)
        __builtin_memcpy(fail_owns, x->fail_owns, count * sizeof(lstate));
    if (x->out_set) {
        restore(f, &x->out);
        restore_owns(f, x->ok_owns, count);
        f->dead = false;
    } else {
        f->dead = true; // no way reaches the end: it always fails
        f->depth = x->floor;
    }
    *failed = x->failed;
    *reg = x->err_reg;
    close_scope(f, f->blocks[x->mark - 1]);
    --f->n_blocks;
    f->floor = x->floor_was;
    f->vis = x->vis_was;
    c->inl_line = x->line_was;
    c->see = x->see_was;
    __builtin_memcpy(f->cap, x->cap_was, sizeof f->cap);
    __builtin_memcpy(f->ro, x->ro_was, sizeof f->ro);
    __builtin_memcpy(f->used, x->used_was, sizeof f->used);
    if (x->mods_saved) // the module names of the code around it
        modview_set(c, &c->mviews[x - c->ictx]);
    --c->n_ictx;
}

// The type of the block parameter of inline procedure `w`, its last input.
static const sig *inline_block_sig(const comp *c, const wordsym *w) {
    return (const sig *)c->btypes.ptr + (w->sig.in[w->sig.n_in - 1] - TY_BLOCK);
}

// Expands inline procedure `index` here; `blk` is the block written at the call, or NULL. The token
// after the call is current, and is again when this returns (or the token after its guard).
static bool inline_expand(comp *c, uint32_t index, iblock *blk, uint32_t line, uint32_t column) {
    fn *f = c->f;
    if (!inline_room(c))
        return false;
    if (index == c->inl_def)
        return error_at(c, PINAX_ERR_SYNTAX, line, column, "an inline procedure does not call itself: its expansion would not end");
    // A body cannot reach itself: the one being defined is refused above, and there is no forward
    // declaration of an inline procedure. A block may call the procedure it is given to again.
    uint32_t bodies = 0;
    for (uint32_t k = 0; k < c->n_ictx; ++k)
        bodies += c->ictx[k].kind == IN_BODY;
    if (bodies == MAX_INL)
        return error_at(c, PINAX_ERR_SYNTAX, line, column, "inline procedures are expanded inside one another at most 8 deep");
    const wordsym  w = *((const wordsym *)c->words.ptr + index);
    name           names[MAX_PARAMS];
    modview        theirs;
    const bool     foreign = index < c->base.words && w.module != c->module; // another module's (K2)
    if (!inline_head(&w, names, foreign ? &theirs : NULL))
        return error_at(c, PINAX_ERR_FORMAT, line, column, "the kept text of this inline procedure is damaged");
    const uint32_t n_args = w.sig.n_in - (w.inl == INL_BLOCK);
    c->sink = false;
    if (f->depth - f->floor < n_args)
        return error_at(c, PINAX_ERR_TYPE, line, column, "the stack does not hold enough values for this procedure");
    for (uint32_t k = 0; k < n_args; ++k) {
        const entry *e = &f->stack[f->depth - n_args + k];
        if (e->type != w.sig.in[k])
            return error_at(c, PINAX_ERR_TYPE, line, column, "an argument has another type than the procedure's signature asks for");
        if (e->owned)
            return error_at(c, PINAX_ERR_TYPE, line, column, "an owned value is lent from a local, not straight from the stack");
    }
    if (!settle_all(c))
        return false;
    sig body_sig = w.sig;
    body_sig.n_in = (uint8_t)n_args;
    inl_ctx *x = inline_open(c, IN_BODY, index, &body_sig, line, column);
    if (!x)
        return false;
    x->blk = blk;
    if (w.inl == INL_BLOCK)
        x->block_name = names[w.sig.n_in - 1];
    if (foreign) { // its names are its module's, and the modules its source opened
        modview_save(c, &c->mviews[x - c->ictx]);
        x->mods_saved = true;
        theirs.module = w.module;
        theirs.foreign = true;
        modview_set(c, &theirs);
    }
    if (w.sig.named) { // the arguments become the body's locals, the last first
        for (uint32_t k = n_args; k-- > 0;) {
            const tid t = w.sig.in[k];
            const int bank = bank_of(t);
            if (f->n_locals == MAX_LOCALS || f->nloc[bank] >= SLOT0 - 1)
                return syntax(c, "too many local variables in this procedure");
            local *l = &f->locals[f->n_locals++];
            *l = (local){.name = names[k], .type = t, .reg = f->nloc[bank]++, .drec = NONE};
            if (f->nloc[bank] > f->maxloc[bank])
                f->maxloc[bank] = f->nloc[bank];
            if (!write_reg(c, l->reg))
                return false;
        }
        f->floor = f->depth;
    } else {
        f->floor = f->depth - n_args;
    }
    x->floor = f->floor;
    if (w.sig.fails && !error_local(c, &x->err_reg))
        return false;
    const pnx_lexer lx = *c->lx;
    const pnx_token tok = c->tok;
    c->lx->source = w.inl_text.text; // the lexer as it stood after the body's do, in its kept text
    c->lx->length = w.inl_text.length;
    c->lx->at = w.inl_at;
    c->lx->line = w.inl_line;
    c->lx->line_start = w.inl_line_start;
    c->lx->depth = 0;
    c->lx->names = 0;
    c->lx->sig = c->lx->in_record = false;
    c->lx->prev_kind = PNX_T_RESERVED;
    c->lx->prev_word = PNX_KW_do;
    if (!advance(c) || !inline_read(c, x))
        return false;
    uint32_t failed;
    uint8_t  reg;
    lstate   fail_owns[MAX_LOCALS];
    bool     fails;
    inline_close(c, x, &failed, &reg, fail_owns, &fails);
    *c->lx = lx;
    c->tok = tok;
    if (!w.sig.fails)
        return true;
    return inline_guard(c, &failed, reg, w.sig.n_out, fails ? fail_owns : NULL);
}

// act call, in a body expanded here: the block written at the call, read where the body calls it, in the
// names of the code around the call. The current token is the block parameter's name.
static bool inline_block(comp *c, inl_ctx *body) {
    fn          *f = c->f;
    const pnx_token at = c->tok;
    if (!advance(c)) // to call
        return false;
    if (c->tok.kind != PNX_T_NAME || !name_is(tok_name(c), "call"))
        return type_error(c, "a block parameter is only called: act call");
    if (!advance(c))
        return false;
    const iblock *b = body->blk;
    const sig     bs = *inline_block_sig(c, (const wordsym *)c->words.ptr + body->word);
    if (f->depth - f->floor < bs.n_in)
        return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "the stack does not hold what the block takes");
    for (uint32_t k = 0; k < bs.n_in; ++k) {
        if (f->stack[f->depth - bs.n_in + k].type != bs.in[k])
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "the block takes another type here");
    }
    if (!settle_all(c))
        return false;
    inl_ctx *x = inline_open(c, IN_BLOCK, body->word, &bs, b->line, b->column);
    if (!x)
        return false;
    if (body->mods_saved) { // the block is the caller's: its module names
        modview_save(c, &c->mviews[x - c->ictx]);
        x->mods_saved = true;
        modview_set(c, &c->mviews[body - c->ictx]);
    }
    for (uint32_t k = 0; k < b->n_cap; ++k) {
        bit_set(f->cap, b->cap_local[k]);
        if (!b->cap_store[k])
            bit_set(f->ro, b->cap_local[k]);
    }
    f->floor = f->depth - bs.n_in;
    x->floor = f->floor;
    if (bs.fails && !error_local(c, &x->err_reg))
        return false;
    const pnx_lexer lx = *c->lx;
    const pnx_token tok = c->tok;
    *c->lx = b->lx;
    c->tok = b->tok;
    if (!inline_read(c, x))
        return false;
    for (uint32_t k = 0; k < b->n_cap; ++k) { // the list says no more than the block does
        if (!bit_of(f->used, b->cap_local[k]))
            return error_at(c, PINAX_ERR_SYNTAX, b->line, b->column, "a name of the block's list is not used by the block");
    }
    uint32_t failed;
    uint8_t  reg;
    lstate   fail_owns[MAX_LOCALS];
    bool     fails;
    inline_close(c, x, &failed, &reg, fail_owns, &fails);
    *c->lx = lx;
    c->tok = tok;
    if (!bs.fails)
        return true;
    return inline_guard(c, &failed, reg, bs.n_out, fails ? fail_owns : NULL);
}

// do [ ( list ) ] ... end NAME, where NAME is an inline procedure that takes a block. The current token
// is the do; the block is only read where the body calls it.
static bool inline_block_call(comp *c, uint32_t index) {
    fn *f = c->f;
    const pnx_token at = c->tok;
    const wordsym  *w = (const wordsym *)c->words.ptr + index;
    if (w->inl != INL_BLOCK)
        return error_at(c, PINAX_ERR_SYNTAX, at.line, at.column, "this inline procedure takes no block");
    const pnx_lexer after = c->scan_after; // the lexer past the procedure's name
    iblock *b = arena_alloc(c, sizeof(iblock));
    if (!b)
        return false;
    __builtin_memset(b, 0, sizeof *b);
    b->line = at.line;
    b->column = at.column;
    if (!advance(c))
        return false;
    if (c->tok.kind == PNX_T_LPAREN) { // ( a, to b ) : the locals the block reads, and those it also stores into
        if (!advance(c))
            return false;
        while (c->tok.kind != PNX_T_RPAREN) {
            const bool store = is_word(c, PNX_KW_to);
            if (store && !advance(c))
                return false;
            if (c->tok.kind != PNX_T_NAME)
                return name_due(c, "the list of a block names locals: do (n, to total) ... end");
            const name n = tok_name(c);
            local     *l = find_local(f, n);
            if (!l)
                return outside_local(c, n) ? outside_error(c)
                                           : error(c, PINAX_ERR_NOT_FOUND, "the list of a block names locals of the code around it");
            if (store && local_ro(f, l))
                return type_error(c, "this local is listed for reading where this block is written; it cannot be stored into");
            if (l->state == L_OWNS || is_ref(l->type) || l->type == TY_ARGS)
                return type_error(c, "an owned local, a collection parameter or an args is not listed yet");
            const uint8_t k = (uint8_t)(l - f->locals);
            for (uint32_t j = 0; j < b->n_cap; ++j) {
                if (b->cap_local[j] == k)
                    return syntax(c, "a name is listed once");
            }
            if (b->n_cap == MAX_CAPS)
                return syntax(c, "a block lists at most 16 names");
            b->cap_local[b->n_cap] = k;
            b->cap_store[b->n_cap++] = store;
            if (!advance(c))
                return false;
            if (c->tok.kind == PNX_T_COMMA) {
                if (!advance(c))
                    return false;
            } else if (c->tok.kind != PNX_T_RPAREN) {
                return syntax(c, "the names of a block's list are separated by commas: do (n, to total) ... end");
            }
        }
        if (!advance(c))
            return false;
    }
    b->lx = *c->lx;
    b->tok = c->tok;
    *c->lx = after; // the block is read where the body calls it
    if (!advance(c))
        return false;
    return inline_expand(c, index, b, at.line, at.column);
}

// The inline procedure a name or a path (module.name) calls here, or NONE.
static uint32_t inline_named(comp *c, name n) {
    uint32_t index;
    if (!n.length)
        return NONE;
    uint32_t dot = 0;
    while (dot < n.length && n.text[dot] != '.')
        ++dot;
    if (dot < n.length) { // a word another module exports
        name real;
        const uint32_t m = module_of(c, (name){n.text, dot}, &real) ? source_module(c, real) : NONE;
        if (m == NONE)
            return NONE;
        index = name_first(c, &c->ix_words, &c->words, sizeof(wordsym), (name){n.text + dot + 1, n.length - dot - 1}, 0,
                           c->base.words, wordsym_from, m);
    } else if (find_local(c->f, n) || find_const(c, n) || find_global(c, n) != NONE || !find_word(c, n, &index)) {
        return NONE;
    }
    return index != NONE && ((const wordsym *)c->words.ptr + index)->inl ? index : NONE;
}

// The signature of an inline definition: at most one block, its last input; no collection, owned
// value or args yet.
static bool inline_sig_check(comp *c, wordsym *w) {
    const sig *s = &w->sig;
    w->inl = INL_PLAIN;
    if (c->inl_blocks & (c->inl_blocks - 1))
        return syntax(c, "an inline procedure takes one block");
    for (uint32_t k = 0; k < s->n_in; ++k) {
        if (c->inl_blocks >> k & 1u) {
            if (k != s->n_in - 1u)
                return syntax(c, "the block is the last parameter of an inline procedure");
            w->inl = INL_BLOCK;
            continue;
        }
        if (is_ref(s->in[k]) || s->in_owned[k] || s->in[k] == TY_ARGS)
            return type_error(c, "an inline procedure takes no collection, owned value or args yet");
    }
    for (uint32_t k = 0; k < s->n_out; ++k) {
        if (s->out_owned[k])
            return type_error(c, "an inline procedure gives no owned value yet");
    }
    return true;
}

// The text an inline procedure is read from at each call, kept with the names (K2): a head of the names of
// its inputs and of the modules its source has opened, then its body, from the start of the line of its
// first token to its end. Bytes: n, then n names; m, s, the s numbers of the order, then m pairs of names
// (as written, the module); a name is its length and its bytes.
static bool inline_keep_text(comp *c, uint32_t word, uint32_t from, uint32_t first, uint32_t line, uint32_t to) {
    wordsym       *w = (wordsym *)c->words.ptr + word;
    const sig     *s = &w->sig;
    size_t         head = 3 + c->n_search;
    for (uint32_t k = 0; k < s->n_in; ++k)
        head += 1 + (s->names ? s->names->all[k].length : 0);
    for (uint32_t k = 0; k < c->n_modules; ++k)
        head += 2 + c->modules[k].length + c->module_real[k].length;
    const size_t bytes = head + (to - from);
    if (bytes > 0xffffffu)
        return syntax(c, "an inline procedure is at most 16 MB of text");
    uint8_t *p = arena_alloc(c, bytes), *q = p;
    if (!p)
        return false;
#define PUT_NAME(n)                                                                                \
    do {                                                                                           \
        const name nn = (n);                                                                       \
        if (nn.length > 255)                                                                       \
            return syntax(c, "a name is too long for an inline procedure's text");                 \
        *q++ = (uint8_t)nn.length;                                                                 \
        __builtin_memcpy(q, nn.text, nn.length);                                                   \
        q += nn.length;                                                                            \
    } while (0)
    *q++ = s->n_in;
    for (uint32_t k = 0; k < s->n_in; ++k)
        PUT_NAME(s->names ? s->names->all[k] : (name){0});
    *q++ = (uint8_t)c->n_modules;
    *q++ = c->n_search;
    __builtin_memcpy(q, c->search, c->n_search);
    q += c->n_search;
    for (uint32_t k = 0; k < c->n_modules; ++k) {
        PUT_NAME(c->modules[k]);
        PUT_NAME(c->module_real[k]);
    }
#undef PUT_NAME
    __builtin_memcpy(q, c->lx->source + from, to - from);
    w->inl_text = (name){p, (uint32_t)bytes};
    w->inl_line_start = (uint32_t)head;
    w->inl_at = (uint32_t)head + (first - from);
    w->inl_line = line;
    return true;
}

// Reads the head of the text: the names of the inputs into `in` (n_in of them), and, when `mv`, the
// module names. Returns false when the head is damaged.
static bool inline_head(const wordsym *w, name *in, modview *mv) {
    const uint8_t *p = w->inl_text.text, *end = p + w->inl_line_start;
#define TAKE_NAME(out)                                                                             \
    do {                                                                                           \
        if (p >= end || p + 1 + *p > end)                                                          \
            return false;                                                                          \
        (out) = (name){p + 1, *p};                                                                 \
        p += 1 + *p;                                                                               \
    } while (0)
    if (p >= end || *p != w->sig.n_in)
        return false;
    ++p;
    for (uint32_t k = 0; k < w->sig.n_in; ++k)
        TAKE_NAME(in[k]);
    if (!mv)
        return true;
    if (p + 2 > end || p[0] > MAX_MODULES || p[1] > sizeof mv->search || p + 2 + p[1] > end)
        return false;
    mv->n_modules = p[0];
    mv->n_search = p[1];
    __builtin_memcpy(mv->search, p + 2, p[1]);
    p += 2 + p[1];
    for (uint32_t k = 0; k < mv->n_modules; ++k) {
        TAKE_NAME(mv->modules[k]);
        TAKE_NAME(mv->module_real[k]);
    }
#undef TAKE_NAME
    return p == end;
}

// The module names of the code being compiled, saved into `to`, or set from `from`.
static void modview_save(const comp *c, modview *to) {
    __builtin_memcpy(to->modules, c->modules, sizeof c->modules);
    __builtin_memcpy(to->module_real, c->module_real, sizeof c->module_real);
    to->n_modules = c->n_modules;
    to->n_search = c->n_search;
    __builtin_memcpy(to->search, c->search, sizeof c->search);
    to->module = c->module;
    to->foreign = c->foreign;
}

static void modview_set(comp *c, const modview *from) {
    __builtin_memcpy(c->modules, from->modules, sizeof c->modules);
    __builtin_memcpy(c->module_real, from->module_real, sizeof c->module_real);
    c->n_modules = from->n_modules;
    c->n_search = from->n_search;
    __builtin_memcpy(c->search, from->search, sizeof c->search);
    c->module = from->module;
    c->foreign = from->foreign;
}
