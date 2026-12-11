// pinax_compile_rails.h - part of the compiler: stems, the blocks of combining words, rail adapters.
// Not a header: pinax_compile.c includes it once, in its place, so that it shares that file's
// translation unit and its static names (RFC-0059 Q8, RFC-0063 section 10).

// ---- stems and the blocks of combining words ----------------------------------------------

// Finds the word after the end that closes the block opened by the current `do`.
static bool value_block(comp *c, const sig *bs, uint32_t line, uint32_t column);

static bool scan_user(comp *c, name *out, name *dst, bool from_def) {
    *dst = (name){0};
    pnx_lexer lx = *c->lx;
    pnx_token t;
    bool entered = !from_def; // `def SIG do ... end`: the block opens at its do
    for (uint32_t depth = from_def ? 0 : 1; !entered || depth;) {
        if (!pnx_lex_next(&lx, &t))
            return error_at(c, PINAX_ERR_SYNTAX, lx.error_line, lx.error_column, lx.error);
        if (t.kind == PNX_T_END) {
            c->unfinished = true;
            return syntax(c, "this block is not closed by end");
        }
        if (t.kind != PNX_T_RESERVED)
            continue;
        switch (t.word) {
        case PNX_KW_do: case PNX_KW_if: case PNX_KW_loop: case PNX_KW_case: case PNX_KW_match:
        case PNX_KW_of: case PNX_KW_otherwise: case PNX_KW_or_else: case PNX_KW_defer: ++depth; break;
        case PNX_KW_end: --depth; break;
        default: break;
        }
        entered = entered || depth;
    }
    if (!pnx_lex_next(&lx, &t))
        return error_at(c, PINAX_ERR_SYNTAX, lx.error_line, lx.error_column, lx.error);
    c->scan_after = lx;
    // anything but a combining word after the end makes the block a value
    *out = t.kind == PNX_T_NAME ? (name){lx.source + t.start, t.length} : (name){0};
    if (t.kind == PNX_T_PATH) { // rex.with_match and rex.replace_by take a block too, and another module's inline procedure
        const name path = {lx.source + t.start, t.length};
        if (ends_with_word(path, "with_match") || ends_with_word(path, "replace_by") || inline_named(c, path) != NONE)
            *out = path;
        return true;
    }
    if (t.kind == PNX_T_NAME && pnx_lex_next(&lx, &t) && t.kind == PNX_T_NAME) {
        // ... end names map_into : the list to fill stands between the block and its word
        const name next = {lx.source + t.start, t.length};
        if (name_is(next, "map_into") || name_is(next, "filter_into")) {
            *dst = *out;
            *out = next;
        }
    }
    return true;
}

// Turns the stem on top of the stack into the registers of a loop: `cur` runs up to `lim`.
// The operands stay on the stack, marked as belonging to the block. Returns their count.
static bool guard_op(comp *c, tid out);
static bool found_or_fail(comp *c, tid type, uint32_t value, uint32_t flag);

static local *new_local(comp *c, name n, tid type);
static bool stem_takes(uint8_t kind);
// ---- rail adapters (RFC-0050): skip N, head N, step N, rev --------------------------------------
enum { AD_SKIP = 1, AD_HEAD, AD_STEP, AD_REV, AD_FILTER, AD_MAP, AD_SKIPW, AD_HEADW }; // from AD_FILTER: a block adapter
// xs ys zip : two sides walked together up to the shorter (RFC-0050). A side is an array or a list of plain or str N cells,
// or a range (RFC-0064 I4). The range's bounds stay on the stack, under the zip; the markers of the sides go.
enum { ZS_COLL, ZS_STRS, ZS_RANGE };
static bool zip_side(comp *c, uint32_t top, uint32_t *below, int side) {
    fn *f = c->f;
    const entry e = f->stack[top];
    if (e.type == TY_STEM && e.op == STEM_RANGE && !e.nad && top >= f->floor + 2) {
        c->zip_kind[side] = ZS_RANGE;
        c->zip_t[side] = TY_INT;
        *below = top - 2;
        return true;
    }
    if (e.type != TY_COLL || e.value >= REF_GLOBAL)
        return false;
    const globalsym *g = gsym(c, (uint32_t)e.value);
    if ((g->kind != GK_ARRAY && g->kind != GK_LIST) || g->record != NONE)
        return false;
    c->zip_kind[side] = g->strcap ? ZS_STRS : ZS_COLL;
    c->zip_src[side] = (uint16_t)e.value;
    c->zip_t[side] = g->strcap ? TY_STR : g->type;
    *below = top;
    return true;
}
static bool do_zip(comp *c) {
    fn *f = c->f;
    uint32_t below_b = 0, below_a = 0;
    if (f->depth < f->floor + 2 || !zip_side(c, f->depth - 1, &below_b, 1) || below_b < f->floor + 1 ||
        !zip_side(c, below_b - 1, &below_a, 0))
        return type_error(c, "zip takes two arrays or lists, of int, bool, err, dec N, float or str N cells, or ranges: "
                             "xs ys zip do to y to x ... end each");
    const uint32_t mark_b = f->depth - 1, mark_a = below_b - 1; // the markers go; a range's bounds stay
    __builtin_memmove(f->stack + mark_a, f->stack + mark_a + 1, (mark_b - mark_a - 1) * sizeof(entry));
    f->depth -= 2;
    return push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = STEM_ZIP}) && advance(c);
}
// The value of side `side` at index cur into reg.
static bool zip_element(comp *c, int side, uint32_t reg, uint32_t cur) {
    const uint32_t src = c->zip_src[side];
    if (c->zip_kind[side] == ZS_RANGE)
        return emit(c, PNX_ABC(PNX_ADD, reg, c->zip_lo[side], cur)) != NONE;
    if (c->zip_kind[side] == ZS_STRS) { // the text of cell cur: its row, then the view
        const uint32_t row = top_slot(c, BANK_I, 1);
        return emit(c, PNX_ABC(PNX_ADDI, row, cur, 1)) != NONE && emit(c, PNX_ABC(PNX_FGETS, reg, row, 0)) != NONE &&
               emit(c, PNX_FIELD(src, 0, gsym(c, src)->strcap)) != NONE;
    }
    return emit_g(c, PNX_AGET, reg, cur, src) != NONE;
}
static int block_adapter_id(name n) {
    return name_is(n, "filter") ? AD_FILTER : name_is(n, "map") ? AD_MAP : name_is(n, "skip_while") ? AD_SKIPW
         : name_is(n, "head_while") ? AD_HEADW : 0;
}
static int adapter_id(name n) {
    return name_is(n, "skip") ? AD_SKIP : name_is(n, "head") ? AD_HEAD : name_is(n, "step") ? AD_STEP
         : name_is(n, "rev") ? AD_REV : 0;
}

// The adapter word on the current token, after a rail. N is code up to a comma, a `do` or the next adapter:
// it is kept in a register of its own, read once before the loop.
static bool do_adapter(comp *c, int id) {
    fn *f = c->f;
    const uint32_t rail = f->depth - 1;
    if (f->stack[rail].nad >= MAX_ADAPT || c->n_adrec == MAX_ADREC)
        return syntax(c, "a chain holds sixteen adapters at most");
    for (uint32_t k = 0; k < f->stack[rail].nad; ++k) {
        const uint8_t kind = c->adrec[f->stack[rail].ad0 + k].kind;
        if (kind == AD_STEP)
            return syntax(c, "step comes last in a chain: nothing follows it");
        if (kind >= AD_FILTER && !(f->stack[rail].type == TY_STEM && stem_takes(f->stack[rail].op) && id <= AD_HEAD))
            return syntax(c, "skip, head, step and rev come before filter, map, skip_while and head_while in a chain");
    }
    if (!advance(c))
        return false;
    uint8_t reg = 0;
    if (id != AD_REV) {
        const uint32_t first = f->depth, floor = f->floor, blocks = f->n_blocks;
        f->floor = first;
        while (c->tok.kind != PNX_T_COMMA && !is_word(c, PNX_KW_do) &&
               !(c->tok.kind == PNX_T_NAME && f->depth > first &&
                 (adapter_id(tok_name(c)) || name_is(tok_name(c), "sum") || name_is(tok_name(c), "minimum") ||
                  name_is(tok_name(c), "maximum")))) {
            if (c->tok.kind == PNX_T_END || c->tok.kind == PNX_T_DOT)
                return syntax(c, "an adapter is followed by its N and then do: scores skip 2 do ... end each");
            if (!body_token(c))
                return false;
            if (f->n_blocks != blocks)
                return syntax(c, "N is plain code: no block opens or closes in it");
        }
        f->floor = floor;
        if (f->dead || f->depth != first + 1 || f->stack[first].type != TY_INT)
            return type_error(c, "N is one int: scores skip 2 do ... end each");
        uint32_t src;
        if (!reg_of(c, first, &src))
            return false;
        local *l = new_local(c, (name){0}, TY_INT);
        if (!l || emit(c, PNX_ABC(PNX_MOVI, l->reg, src, 0)) == NONE)
            return false;
        reg = (uint8_t)l->reg;
        --f->depth;
        if (c->tok.kind == PNX_T_COMMA && !advance(c))
            return false;
    }
    entry *e = &f->stack[rail];
    if (c->n_adrec == MAX_ADREC || (e->nad && e->ad0 + e->nad != c->n_adrec))
        return syntax(c, "too many adapters are being written at once");
    if (!e->nad)
        e->ad0 = (uint8_t)c->n_adrec;
    c->adrec[c->n_adrec++] = (adrec){.kind = (uint8_t)id, .reg = reg};
    ++e->nad;
    return true;
}

// do ... end filter | map | skip_while | head_while after a rail: where the block begins is kept; it is compiled where the
// loop reads an element, once the loop is open. The lexer goes on past the adapter word.
static bool capture_adapter_block(comp *c, name user) {
    fn *f = c->f;
    const uint32_t rail = f->depth - 1;
    entry *e = &f->stack[rail];
    if (e->nad >= MAX_ADAPT)
        return syntax(c, "a chain holds sixteen adapters at most");
    if (c->n_adrec == MAX_ADREC || (e->nad && e->ad0 + e->nad != c->n_adrec))
        return syntax(c, "too many adapters are being written at once");
    if (!e->nad)
        e->ad0 = (uint8_t)c->n_adrec;
    c->adrec[c->n_adrec++] = (adrec){.pos = {c->lx->at, c->lx->line, c->lx->line_start}, .kind = (uint8_t)block_adapter_id(user)};
    ++e->nad;
    *c->lx = c->scan_after;
    return advance(c);
}

// The block adapters of a rail, taken by stem_begin: the flag of each skip_while is made before the loop begins
typedef struct abset { uint8_t n, kind[MAX_ADAPT], idx[MAX_ADAPT], flag[MAX_ADAPT]; lpos pos[MAX_ADAPT]; } abset;
static bool ab_init(comp *c, abset *a) {
    *a = (abset){.n = c->ab_n};
    for (uint32_t k = 0; k < c->ab_n; ++k) {
        a->kind[k] = c->ab_kind[k];
        a->idx[k] = c->ab_idx[k];
        a->pos[k] = c->ab_pos[k];
        if (a->kind[k] == AD_SKIP || a->kind[k] == AD_HEAD) { // a count of the pieces seen
            local *l = new_local(c, (name){0}, TY_INT);
            if (!l || emit(c, PNX_ABX(PNX_LOADI, l->reg, 0)) == NONE)
                return false;
            a->flag[k] = (uint8_t)l->reg;
        }
        if (a->kind[k] == AD_SKIPW) {
            local *l = new_local(c, (name){0}, TY_INT);
            if (!l || emit(c, PNX_ABX(PNX_LOADI, l->reg, 1)) == NONE)
                return false;
            a->flag[k] = (uint8_t)l->reg;
        }
    }
    return true;
}

// At the top of a turn of an open rail, before the next piece is taken: a `head` that has let N pieces pass ends the walk,
// so the source is not read for a piece nobody will use (the evaluation is lazy).
static bool ab_pre(comp *c, const abset *a, uint32_t *leave) {
    for (uint32_t k = 0; k < a->n; ++k) {
        if (a->kind[k] == AD_HEAD &&
            (emit(c, PNX_ABC(PNX_JLT, a->flag[k], a->idx[k], 1)) == NONE || !jump_later(c, leave)))
            return false;
    }
    return true;
}

// What a map may change an element into (RFC-0064 I4): a value one register of the I bank holds, int, bool, err,
// dec N, float, a narrow integer or a type declared over one of these. Not a str, a row, a reference, a handle, a block.
static bool map_type(const comp *c, tid type) {
    const tid base = base_of(c, type);
    return bank_of(type) == BANK_I && !is_row(type) && !is_ref(type) && !is_handle(type) && !is_block(type) &&
           (base == TY_INT || base == TY_BOOL || base == TY_ERR || base == TY_FLOAT || is_narrow(base));
}

// Runs the blocks of the adapters on the element in `reg` (of type `*etype`), in the order written. `skip` is the chain
// of jumps to the end of the turn (the element does not count), `leave` the chain that ends the loop. A map may change
// the element's type: its value then goes to `dst` when that is not NONE and the type is `dst_t`, otherwise to a local of
// its own; `*etype` is the type at the end. When the type is not changed, the element stays in `reg`.
static bool ab_run(comp *c, const abset *a, uint32_t reg, tid *etype_io, uint32_t dst, tid dst_t, uint32_t *skip,
                   uint32_t *leave) {
    fn *f = c->f;
    tid etype = *etype_io;
    for (uint32_t k = 0; k < a->n; ++k) {
        if (a->kind[k] == AD_SKIP) { // the first N pieces do not count
            if (emit(c, PNX_ABC(PNX_JLE, a->idx[k], a->flag[k], 2)) == NONE ||
                emit(c, PNX_ABC(PNX_ADDI, a->flag[k], a->flag[k], 1)) == NONE || !jump_later(c, skip))
                return false;
            continue;
        }
        if (a->kind[k] == AD_HEAD) { // N pieces have passed: the walk was ended before the next was taken (ab_pre)
            if (emit(c, PNX_ABC(PNX_ADDI, a->flag[k], a->flag[k], 1)) == NONE)
                return false;
            continue;
        }
        const pnx_lexer lx = *c->lx;
        const pnx_token tok = c->tok;
        const uint32_t depth = f->depth, floor = f->floor, n_locals = f->n_locals, n_blocks = f->n_blocks;
        const uint8_t  nloc[2] = {f->nloc[0], f->nloc[1]};
        uint32_t       pass = NONE;
        local         *alias = NULL; // the final block's name, standing for this element while the block runs
        local          alias_was = {0};
        if (a->kind[k] == AD_SKIPW && (emit(c, PNX_ABC(PNX_JNEI, a->flag[k], 0, 1)) == NONE || !jump_later(c, &pass)))
            return false;
        c->lx->at = a->pos[k].at;
        c->lx->line = a->pos[k].line;
        c->lx->line_start = a->pos[k].line_start;
        if (!advance(c))
            return false;
        f->floor = depth;
        if (is_word(c, PNX_KW_to)) { // do to x ... end
            if (!advance(c))
                return false;
            if (c->tok.kind != PNX_T_NAME)
                return name_due(c, "to is followed by the name the block takes");
            local *same = (local *)find_local(f, tok_name(c)); // the name of the combining block's own element: the same value
            const bool final = same && (dst != NONE ? same->reg == dst && same->type == dst_t
                                                    : c->probe_local != NONE && same == &f->locals[c->probe_local]);
            if (same && same->reg == reg && bank_of(same->type) == bank_of(etype)) {
                if (!advance(c))
                    return false;
            } else if (final) { // the final block's name, before a map changed the type: here it is this element
                alias = same;
                alias_was = *same;
                same->type = etype;
                same->reg = (uint8_t)reg;
                if (!advance(c))
                    return false;
            } else {
                local *l = new_local(c, tok_name(c), etype);
                if (!l || !move_slot(c, etype, l->reg, reg) || !advance(c))
                    return false;
            }
            if (is_word(c, PNX_KW_to))
                return syntax(c, "the block of an adapter takes one element: do to x ... end");
        } else if (!push_slot(c, etype) || !move_slot(c, etype, slot_of(c, f->depth - 1), reg)) {
            return false;
        }
        fn *const saved_fn = c->ad_fn;
        const uint32_t saved_floor = c->ad_floor;
        c->ad_fn = f;
        c->ad_floor = n_blocks;
        while (!(is_word(c, PNX_KW_end) && f->n_blocks == n_blocks)) {
            if (c->tok.kind == PNX_T_END)
                return syntax(c, "the block of an adapter is not closed by end");
            if (!body_token(c))
                return false;
        }
        c->ad_fn = saved_fn;
        c->ad_floor = saved_floor;
        if (f->dead)
            return type_error(c, "the block of an adapter does not leave the procedure or the loop");
        const bool value = a->kind[k] == AD_MAP;
        const tid  got   = f->depth == depth + 1 ? f->stack[depth].type : TY_NONE;
        if (f->depth != depth + 1 || (value ? got != etype && !map_type(c, got) : got != TY_BOOL))
            return type_error(c, value ? "the block of map gives one value: of the element's type, or int, bool, err, "
                                         "dec N, float, a narrow integer or a type declared over one"
                                       : "the block of this adapter gives one bool: its verdict on the element");
        uint32_t moved = NONE; // a map that changes the type: the slot of its value, until the locals are given back
        if (value) {
            if (!settle(c, depth))
                return false;
            if (got == etype && !move_slot(c, etype, reg, slot_of(c, depth)))
                return false;
            if (got != etype)
                moved = slot_of(c, depth);
            --f->depth;
        } else {
            entry v;
            if (!pop_cond(c, &v) || !settle_all(c))
                return false;
            if (f->depth != depth)
                return type_error(c, "the block of an adapter leaves nothing but its verdict");
            if (a->kind[k] == AD_FILTER) { // false: the element is dropped
                if (!cond_jump(c, &v, 1) || !jump_later(c, skip))
                    return false;
            } else if (a->kind[k] == AD_HEADW) { // false: the walk ends
                if (!cond_jump(c, &v, 1) || !jump_later(c, leave))
                    return false;
            } else { // skip_while: true drops the element, the first false opens the flag
                if (!cond_jump(c, &v, 2) || emit(c, PNX_ABX(PNX_LOADI, a->flag[k], 0)) == NONE ||
                    emit(c, PNX_AX(PNX_JMP, 1)) == NONE || !jump_later(c, skip))
                    return false;
            }
        }
        if (pass != NONE)
            land(c, &pass);
        for (uint32_t j = n_locals; j < f->n_locals; ++j) {
            if (f->locals[j].drec != NONE)
                ((dlocal *)f->dlocals.ptr)[f->locals[j].drec].to = f->code.n;
        }
        f->n_locals = n_locals;
        f->nloc[0] = nloc[0];
        f->nloc[1] = nloc[1];
        f->floor = floor;
        f->depth = depth;
        f->def_at = NONE;
        *c->lx = lx;
        c->tok = tok;
        if (alias)
            *alias = alias_was;
        if (moved != NONE) { // the new type's value: to dst, or to a local of its own that outlives this block
            uint32_t to = dst;
            if (dst == NONE || got != dst_t) {
                const local *l = new_local(c, (name){0}, got);
                if (!l)
                    return false;
                to = l->reg;
            }
            if (!move_slot(c, got, to, moved))
                return false;
            reg = to;
            etype = got;
            if (dst == NONE && c->probe_local != NONE) { // the probe: the final block's name now holds this, as dst would
                f->locals[c->probe_local].type = got;
                f->locals[c->probe_local].reg  = (uint8_t)to;
            }
        }
    }
    *etype_io = etype;
    return true;
}

// The window of a sized rail is [cur, lim); the adapters change it before the loop, in the order written. A reversed
// rail reads the element K - cur, with K = first + last of the window.
static bool apply_adapters(comp *c, const entry *rail, uint8_t kind, uint8_t cur, uint8_t lim) {
    fn *f = c->f;
    bool window = false;
    for (uint32_t k = 0; k < rail->nad; ++k)
        window = window || c->adrec[rail->ad0 + k].kind < AD_FILTER;
    if (!window)
        return true;
    if (stem_takes(kind)) { // an open rail: skip and head count the pieces as they come; the others need a closed one
        c->ab_n = 0; // in the order written, the counting ones among the blocks
        for (uint32_t k = 0; k < rail->nad; ++k) {
            const adrec *r = &c->adrec[rail->ad0 + k];
            const uint8_t id = r->kind;
            if (id == AD_STEP || id == AD_REV)
                return type_error(c, "step and rev need a closed rail (a range, an array, a list, the bytes of a str); this rail is open: its length is not known before the walk");
            if (id < AD_FILTER) {
                if (emit(c, PNX_ABC(PNX_JGEI, r->reg, 0, 1)) == NONE ||
                    emit(c, PNX_ABX(PNX_FAULT, 0, PINAX_ERR_RANGE)) == NONE)
                    return false;
            }
            c->ab_kind[c->ab_n] = id;
            c->ab_pos[c->ab_n] = r->pos;
            c->ab_idx[c->ab_n++] = r->reg;
        }
        return true;
    }
    if (kind != STEM_RANGE && kind != STEM_COLL && kind != STEM_ROWS && kind != STEM_STRS && kind != STEM_BYTES &&
        kind != STEM_ZIP) // a zip walks [0, the shorter length): its window is closed like an array's
        return type_error(c, "skip, head, step and rev need a closed rail: a range, an array, a list, the bytes of a str, a zip");
    bool    rev = false;
    uint8_t stride = 0xff;
    local  *tmp = new_local(c, (name){0}, TY_INT);
    if (!tmp)
        return false;
    for (uint32_t k = 0; k < rail->nad; ++k) {
        const uint8_t id = c->adrec[rail->ad0 + k].kind, n = c->adrec[rail->ad0 + k].reg;
        if (id >= AD_FILTER)
            continue;
        if (id == AD_REV) {
            rev = !rev;
            continue;
        }
        const bool positive = id == AD_STEP;
        if (emit(c, PNX_ABC(PNX_JGEI, n, positive ? 1 : 0, 1)) == NONE || emit(c, PNX_ABX(PNX_FAULT, 0, PINAX_ERR_RANGE)) == NONE)
            return false;
        if (id == AD_STEP) {
            stride = n;
        } else if (id == AD_SKIP && !rev) { // cur = min(cur + N, lim)
            if (emit(c, PNX_ABC(PNX_ADD, cur, cur, n)) == NONE || emit(c, PNX_ABC(PNX_JLE, cur, lim, 1)) == NONE ||
                emit(c, PNX_ABC(PNX_MOVI, cur, lim, 0)) == NONE)
                return false;
        } else if (id == AD_SKIP) { // lim = max(lim - N, cur)
            if (emit(c, PNX_ABC(PNX_SUB, lim, lim, n)) == NONE || emit(c, PNX_ABC(PNX_JLE, cur, lim, 1)) == NONE ||
                emit(c, PNX_ABC(PNX_MOVI, lim, cur, 0)) == NONE)
                return false;
        } else if (!rev) { // head: lim = min(lim, cur + N)
            if (emit(c, PNX_ABC(PNX_ADD, tmp->reg, cur, n)) == NONE || emit(c, PNX_ABC(PNX_JLE, lim, tmp->reg, 1)) == NONE ||
                emit(c, PNX_ABC(PNX_MOVI, lim, tmp->reg, 0)) == NONE)
                return false;
        } else { // head, reversed: cur = max(cur, lim - N)
            if (emit(c, PNX_ABC(PNX_SUB, tmp->reg, lim, n)) == NONE || emit(c, PNX_ABC(PNX_JLE, tmp->reg, cur, 1)) == NONE ||
                emit(c, PNX_ABC(PNX_MOVI, cur, tmp->reg, 0)) == NONE)
                return false;
        }
    }
    c->ad_any = true;
    c->ad_stride = stride;
    c->ad_krev = 0xff;
    c->ad_tmp = (uint8_t)tmp->reg;
    if (rev) {
        local *k = new_local(c, (name){0}, TY_INT);
        if (!k || emit(c, PNX_ABC(PNX_ADD, k->reg, cur, lim)) == NONE ||
            emit(c, PNX_ABC(PNX_ADDI, k->reg, k->reg, (uint8_t)(int8_t)-1)) == NONE)
            return false;
        c->ad_krev = (uint8_t)k->reg;
    }
    (void)f;
    return true;
}

static local *new_local(comp *c, name n, tid type);
static bool stem_begin_raw(comp *c, uint8_t *kind, uint8_t *cur, uint8_t *lim, uint16_t *src, uint8_t *count,
                           tid *element);
static bool apply_adapters(comp *c, const entry *rail, uint8_t kind, uint8_t cur, uint8_t lim);
// The type the maps of a rail leave its element in (RFC-0064 I4). The block adapters are compiled once on a register of
// the walk's type, to see what their blocks give, and everything that compiling wrote is taken back: the code, the
// procedure's counters and locals, the rail's state in the compiler, the constants, and what value blocks inside them
// added (imports and block types are found again by search, so the real compile numbers them the same). The real
// compile follows, with the type known. A probe inside the block of a probe is the next of MAX_PROBE copies.
#ifndef PNX_PROBE_ALL
#define PNX_PROBE_ALL 0 // 1: every rail with a block adapter is probed, to test that the probe takes everything back
#endif
struct probe_save {
    fn      f;
    uint8_t rail[offsetof(comp, in_defer) - offsetof(comp, scan_after)];
    uint32_t words, pending, localrecs, truncs, tedges, lends, sconst, strbytes, iconst;
};
static bool map_probe(comp *c, tid *element, name held, name acc_name, tid acc) {
    if (c->n_probe == MAX_PROBE)
        return type_error(c, "the maps of rails are nested too deeply in the blocks of other maps");
    struct probe_save *s = c->probe[c->n_probe];
    if (!s) {
        s = c->probe[c->n_probe] = arena_alloc(c, sizeof *s);
        if (!s)
            return false;
    }
    ++c->n_probe;
    fn *f = c->f;
    __builtin_memcpy(&s->f, f, sizeof *f);
    __builtin_memcpy(s->rail, (const uint8_t *)c + offsetof(comp, scan_after), sizeof s->rail);
    s->words     = c->words.n;
    s->pending   = c->pending.n;
    s->localrecs = c->localrecs.n;
    s->truncs    = c->truncs.n;
    s->tedges    = c->tedges.n;
    s->lends     = c->lends.n;
    s->sconst    = c->sconst.n; // the constants are not shared: a string the probe added would be numbered twice
    s->strbytes  = c->strbytes.n;
    s->iconst    = c->iconst.n;
    tid       type = *element;
    abset     ab;
    uint32_t  skip = NONE, leave = NONE;
    // the element as the final block's name holds it, when it names one: a map's block sees that name, as it will
    const uint32_t outer = c->probe_local;
    if (acc != TY_NONE && !new_local(c, acc_name, acc))
        return false;
    const local   *l     = new_local(c, held, type);
    c->probe_local       = l && held.length ? (uint32_t)(l - f->locals) : NONE;
    const bool ok        = l && ab_init(c, &ab) && ab_run(c, &ab, l->reg, &type, NONE, TY_NONE, &skip, &leave);
    c->probe_local       = outer;
    if (!ok)
        return false; // what the probe found wrong, the compile finds: the error stands
    const vec code = f->code, lines = f->lines, dlocals = f->dlocals;
    __builtin_memcpy(f, &s->f, sizeof *f);
    f->code    = code;
    f->lines   = lines;
    f->dlocals = dlocals;
    f->code.n    = s->f.code.n;
    f->lines.n   = s->f.lines.n;
    f->dlocals.n = s->f.dlocals.n;
    __builtin_memcpy((uint8_t *)c + offsetof(comp, scan_after), s->rail, sizeof s->rail);
    c->words.n     = s->words;
    c->pending.n   = s->pending;
    c->localrecs.n = s->localrecs;
    c->truncs.n    = s->truncs;
    c->tedges.n    = s->tedges;
    c->lends.n     = s->lends;
    c->sconst.n    = s->sconst;
    c->strbytes.n  = s->strbytes;
    c->iconst.n    = s->iconst;
    --c->n_probe;
    *element = type;
    return true;
}

static bool stem_begin(comp *c, uint8_t *kind, uint8_t *cur, uint8_t *lim, uint16_t *src, uint8_t *count,
                       tid *element) {
    fn *f = c->f;
    const bool ok = c->ad_ok;
    const name final_name = c->probe_name, acc_name = c->probe_acc; // set by the caller for this stem only
    c->probe_name = c->probe_acc = (name){0};
    c->ad_ok = false;
    c->ad_any = false;
    c->el_n = 1;
    const entry rail = f->stack[f->depth - 1];
    if (rail.nad && !ok)
        return type_error(c, "an adapter (skip, head, step, rev, filter, map ...) is taken by each, fold, count, any, all, first, map_into, filter_into, sum, minimum and maximum");
    c->ab_n = 0;
    for (uint32_t k = 0; k < rail.nad; ++k) {
        const adrec *r = &c->adrec[rail.ad0 + k];
        if (r->kind >= AD_FILTER) {
            c->ab_kind[c->ab_n] = r->kind;
            c->ab_pos[c->ab_n] = r->pos;
            c->ab_idx[c->ab_n++] = r->reg;
        }
    }
    if (!stem_begin_raw(c, kind, cur, lim, src, count, element))
        return false;
    c->walk_t = *element;
    if (!rail.nad)
        return true;
    const bool applied = apply_adapters(c, &rail, *kind, *cur, *lim);
    c->n_adrec = rail.ad0; // the chain is taken: its records are free again
    bool maps = false;
    for (uint32_t k = 0; k < c->ab_n; ++k)
        maps = maps || c->ab_kind[k] == AD_MAP;
    if (!applied || c->el_n > 1 || !(maps || (PNX_PROBE_ALL && c->ab_n))) // several values: no block adapter (stem_block)
        return applied;
    // fold's accumulator: the value under the rail's operands, named before the block adapters are compiled
    const tid acc = acc_name.length && f->depth >= f->floor + *count + 1u ? f->stack[f->depth - *count - 1].type : TY_NONE;
    return map_probe(c, element, final_name, acc_name, acc);
}

static bool stem_begin_raw(comp *c, uint8_t *kind, uint8_t *cur, uint8_t *lim, uint16_t *src, uint8_t *count,
                           tid *element) {
    fn *f = c->f;
    const bool pool_each = c->pool_each; // set for this stem only, by the each of stem_block
    c->pool_each = false;
    const entry stem = f->stack[--f->depth];
    *kind = stem.op;
    *src = 0;
    *element = TY_INT;
    if (stem.type == TY_STEM && stem.op == STEM_ZIP) { // an index, and the shorter length; a range's bounds lie below
        uint32_t at = f->depth, hi[2] = {0, 0};
        for (int side = 1; side >= 0; --side) {
            if (c->zip_kind[side] != ZS_RANGE)
                continue;
            at -= 2;
            f->stack[at].hidden = f->stack[at + 1].hidden = true;
            c->zip_lo[side] = (uint8_t)slot_of(c, at);
            hi[side] = slot_of(c, at + 1);
        }
        const uint8_t bounds = (uint8_t)(f->depth - at);
        if (!push_slot(c, TY_INT) || !push_slot(c, TY_INT))
            return false;
        f->stack[f->depth - 2].hidden = f->stack[f->depth - 1].hidden = true;
        *src = c->zip_src[0];
        *cur = (uint8_t)slot_of(c, f->depth - 2);
        *lim = (uint8_t)slot_of(c, f->depth - 1);
        *count = (uint8_t)(2 + bounds);
        *element = c->zip_t[0];
        c->el_n = 2;
        c->el_t[0] = c->zip_t[0];
        c->el_t[1] = c->zip_t[1];
        const uint32_t other = top_slot(c, BANK_I, 1);
        const uint32_t len[2] = {*lim, other};
        if (emit(c, PNX_ABX(PNX_LOADI, *cur, 0)) == NONE)
            return false;
        for (int side = 0; side < 2; ++side) { // a range's length is hi - lo; a negative one walks nothing
            if (emit(c, c->zip_kind[side] == ZS_RANGE ? PNX_ABC(PNX_SUB, len[side], hi[side], c->zip_lo[side])
                                                      : PNX_ABX(PNX_GLEN, len[side], c->zip_src[side])) == NONE)
                return false;
        }
        return emit(c, PNX_ABC(PNX_JLE, *lim, other, 1)) != NONE && emit(c, PNX_ABC(PNX_MOVI, *lim, other, 0)) != NONE;
    }
    if (stem.type == TY_COLL) { // an array or list: an index and the length
        const globalsym *g = gsym(c, stem.value);
        if (g->kind == GK_POOL) { // RFC-0038: a slot counter; the next live row is taken from it
            if (!pool_each)
                return type_error(c, "a pool is walked by each only");
            if (!push_slot(c, TY_INT))
                return false;
            f->stack[f->depth - 1].hidden = true;
            *kind = STEM_POOL;
            *src = (uint16_t)stem.value;
            *cur = (uint8_t)slot_of(c, f->depth - 1);
            *lim = 0;
            *count = 1;
            *element = g->type;
            return emit(c, PNX_ABX(PNX_LOADI, *cur, 0)) != NONE;
        }
        if (g->kind != GK_ARRAY && g->kind != GK_LIST)
            return type_error(c, "only an array, a list or a pool is a rail (not a queue, a buffer or an index)");
        if (!push_slot(c, TY_INT) || !push_slot(c, TY_INT))
            return false;
        f->stack[f->depth - 2].hidden = f->stack[f->depth - 1].hidden = true;
        *kind = g->record != NONE ? STEM_ROWS : g->strcap ? STEM_STRS : STEM_COLL;
        *src = (uint16_t)stem.value;
        *cur = (uint8_t)slot_of(c, f->depth - 2);
        *lim = (uint8_t)slot_of(c, f->depth - 1);
        *count = 2;
        *element = g->type;
        return emit(c, PNX_ABX(PNX_LOADI, *cur, 0)) != NONE && emit(c, PNX_ABX(PNX_GLEN, *lim, (uint32_t)stem.value)) != NONE;
    }
    if (stem.op == STEM_JSON_I || stem.op == STEM_JSON_M) { // the text, with the path under it when there is one
        f->stack[f->depth - 1].hidden = true;
        *src = (uint16_t)slot_of(c, f->depth - 1);
        *cur = 0;
        *lim = 0;
        *count = 1;
        if (stem.a) {
            f->stack[f->depth - 2].hidden = true;
            c->json_path = (uint8_t)slot_of(c, f->depth - 2);
            *count = 2;
        }
        c->json_has_path = stem.a;
        c->el_n = stem.op == STEM_JSON_I ? 2 : 3;
        c->el_t[0] = stem.op == STEM_JSON_I ? TY_INT : TY_STR;
        c->el_t[1] = stem.op == STEM_JSON_I ? TY_STR : TY_INT;
        c->el_t[2] = TY_STR;
        *element = c->el_t[0];
        return true;
    }
    if (stem.op == STEM_SQL) { // the statement, and a count of the rows given
        f->stack[f->depth - 1].hidden = true;
        *src = (uint16_t)slot_of(c, f->depth - 1);
        if (!push_slot(c, TY_INT))
            return false;
        f->stack[f->depth - 1].hidden = true;
        *cur = (uint8_t)slot_of(c, f->depth - 1);
        *lim = 0;
        *count = 2;
        *element = TY_INT;
        return emit(c, PNX_ABX(PNX_LOADI, *cur, 0)) != NONE;
    }
    if (stem.op == STEM_TOML || stem.op == STEM_MD) { // the text is the rest still to read
        f->stack[f->depth - 1].hidden = true;
        *src = (uint16_t)slot_of(c, f->depth - 1);
        *cur = 0;
        *lim = 0;
        *count = 1;
        *element = TY_INT;
        c->el_n = 3;
        c->el_t[0] = TY_INT;
        c->el_t[1] = stem.op == STEM_TOML ? TY_STR : TY_INT;
        c->el_t[2] = TY_STR;
        return true;
    }
    if (stem.op == STEM_WORDS || stem.op == STEM_LINES || stem.op == STEM_SPLIT_BYTE || stem.op == STEM_CHARS ||
        stem.op == STEM_CSV) {
        // the string itself is the rest still to read; for a byte separator, `cur` is the byte
        f->stack[f->depth - 1].hidden = true;
        *src = (uint16_t)slot_of(c, f->depth - 1);
        *cur = (uint8_t)stem.value;
        *lim = 0;
        *count = 1;
        *element = TY_STR;
        return true;
    }
    if (stem.op == STEM_REX || stem.op == STEM_RSPLIT) { // the whole string, its program, and the place reached
        f->stack[f->depth - 2].hidden = f->stack[f->depth - 1].hidden = true;
        *src = (uint8_t)slot_of(c, f->depth - 2);
        *lim = (uint8_t)slot_of(c, f->depth - 1);
        if (!push_slot(c, TY_INT))
            return false;
        f->stack[f->depth - 1].hidden = true;
        *cur = (uint8_t)slot_of(c, f->depth - 1);
        *count = 3;
        *element = TY_STR;
        return emit(c, PNX_ABX(PNX_LOADI, *cur, 0)) != NONE;
    }
    if (stem.op == STEM_SPLIT || stem.op == STEM_PTN) { // the string and, above it, the separator
        f->stack[f->depth - 2].hidden = f->stack[f->depth - 1].hidden = true;
        *src = (uint8_t)slot_of(c, f->depth - 2);
        *lim = (uint8_t)slot_of(c, f->depth - 1);
        *cur = 0;
        *count = 2;
        *element = TY_STR;
        return true;
    }
    if (stem.op == STEM_RANGE) {
        f->stack[f->depth - 2].hidden = f->stack[f->depth - 1].hidden = true;
        *cur = (uint8_t)slot_of(c, f->depth - 2);
        *lim = (uint8_t)slot_of(c, f->depth - 1);
        *count = 2;
        return true;
    }
    // bytes of a string: an index and the length above the string; each byte is a u8 (RFC-0025)
    f->stack[f->depth - 1].hidden = true;
    *src = (uint16_t)slot_of(c, f->depth - 1);
    *element = (tid)(TY_NARROW + PNX_W_U8);
    if (!push_slot(c, TY_INT) || !push_slot(c, TY_INT))
        return false;
    f->stack[f->depth - 2].hidden = f->stack[f->depth - 1].hidden = true;
    *cur = (uint8_t)slot_of(c, f->depth - 2);
    *lim = (uint8_t)slot_of(c, f->depth - 1);
    *count = 3;
    return emit(c, PNX_ABX(PNX_LOADI, *cur, 0)) != NONE && emit(c, PNX_ABC(PNX_SLEN, *lim, *src, 0)) != NONE;
}

// Stems that hand out pieces of a string until none is left.
static bool stem_takes(uint8_t kind) {
    return kind == STEM_WORDS || kind == STEM_LINES || kind == STEM_SPLIT || kind == STEM_SPLIT_BYTE ||
           kind == STEM_CHARS || kind == STEM_PTN || kind == STEM_REX || kind == STEM_RSPLIT || kind == STEM_CSV ||
           kind == STEM_POOL || kind == STEM_SQL || kind == STEM_TOML || kind == STEM_MD || kind == STEM_JSON_I || kind == STEM_JSON_M;
}

// Takes the next piece into `reg`; the instruction after it runs when there is none.
static bool stem_take(comp *c, uint8_t kind, uint32_t reg, uint32_t src, uint32_t cur, uint32_t lim) {
    if ((kind == STEM_REX || kind == STEM_RSPLIT) &&
        emit(c, PNX_ABC(kind == STEM_REX ? PNX_XNEXT : PNX_XSPLIT, cur, reg, src)) == NONE)
        return false;
    if (kind == STEM_REX || kind == STEM_RSPLIT)
        return emit(c, lim) != NONE;
    if (kind == STEM_POOL) // the row into reg, from slot cur on; the pool in the second word
        return emit(c, PNX_ABC(PNX_POOLNX, cur, reg, 0)) != NONE && emit(c, src) != NONE;
    return emit(c, kind == STEM_WORDS   ? PNX_ABC(PNX_SWORD, src, reg, 0)
                   : kind == STEM_CHARS ? PNX_ABC(PNX_SCHAR, src, reg, 0)
                   : kind == STEM_CSV   ? PNX_ABC(PNX_CNEXT, src, reg, 0)
                   : kind == STEM_PTN   ? PNX_ABC(PNX_PNEXT, src, reg, lim)
                   : kind == STEM_REX || kind == STEM_RSPLIT
                       ? PNX_ABC(kind == STEM_REX ? PNX_XNEXT : PNX_XSPLIT, cur, reg, src) // the program: next word
                   : kind == STEM_LINES ? PNX_ABC(PNX_SLINE, src, reg, 0)
                   : kind == STEM_SPLIT ? PNX_ABC(PNX_SNEXTS, src, reg, lim)
                                        : PNX_ABC(PNX_SNEXT, src, reg, cur)) != NONE;
}

// Puts the current element of the stem into `reg`.
static bool stem_element(comp *c, uint8_t kind, uint32_t reg, uint32_t cur, uint32_t src) {
    if (kind == STEM_STRS) { // the text of cell cur: its row, then the view
        const uint32_t row = top_slot(c, BANK_I, 1);
        const globalsym *g = gsym(c, src);
        return emit(c, PNX_ABC(PNX_ADDI, row, cur, 1)) != NONE && emit(c, PNX_ABC(PNX_FGETS, reg, row, 0)) != NONE &&
               emit(c, PNX_FIELD(src, 0, g->strcap)) != NONE;
    }
    if (kind == STEM_ZIP)
        return zip_element(c, 0, reg, cur);
    if (kind == STEM_COLL)
        return emit_g(c, PNX_AGET, reg, cur, src) != NONE;
    return emit(c, kind == STEM_RANGE  ? PNX_ABC(PNX_MOVI, reg, cur, 0)
                   : kind == STEM_ROWS ? PNX_ABC(PNX_ADDI, reg, cur, 1) // the row of index cur
                                       : PNX_ABC(PNX_SBYTE, reg, src, cur)) != NONE;
}

static bool loop_back(comp *c, uint32_t head, uint32_t cur, int step) {
    fn *f = c->f;
    const uint8_t stride = c->loop_stride; // the register plus one, 0 for none
    c->loop_stride = 0;
    if (stride && step) {
        if (emit(c, PNX_ABC(PNX_ADD, cur, cur, stride - 1)) == NONE)
            return false;
    } else if (step && emit(c, PNX_ABC(PNX_ADDI, cur, cur, (uint8_t)(int8_t)step)) == NONE) {
        return false;
    }
    uint32_t n = f->code.n - head + 2;
    if (n > 0xffffu)
        n = 0xffffu;
    if (emit(c, PNX_ABX(PNX_CHECK, 0, n)) == NONE)
        return false;
    f->last_check = f->code.n;
    const uint32_t at = emit(c, 0);
    if (at == NONE)
        return false;
    // Every caller begins its loop with a test that skips one word (JLT cur lim, JGEI cur 1),
    // then a jump out to the place right after this one. Instead of jumping back to that test,
    // test here and go on past it: one instruction less a turn (the loop is rotated).
    const uint32_t first = *code_at(f, head), op = first & 0xffu;
    const int32_t  back = (int32_t)(head + 2) - (int32_t)(at + 1);
    if ((op == PNX_JLT || op == PNX_JGEI) && first >> 24 == 1 && back >= INT8_MIN &&
        (*code_at(f, head + 1) & 0xffu) == PNX_JMP)
        *code_at(f, at) = PNX_ABC(op, (first >> 8) & 0xffu, (first >> 16) & 0xffu, (uint8_t)(int8_t)back);
    else
        *code_at(f, at) = PNX_AX(PNX_JMP, (uint32_t)((int32_t)head - (int32_t)(at + 1)));
    return true;
}

static local *new_local(comp *c, name n, tid type) {
    fn *f = c->f;
    const int bank = bank_of(type);
    if (n.length && !name_is_free(c, n))
        return NULL;
    if (f->n_locals == MAX_LOCALS || f->nloc[bank] >= SLOT0 - 1) {
        syntax(c, "too many local variables in this procedure");
        return NULL;
    }
    local *l = &f->locals[f->n_locals++];
    *l = (local){.name = n, .type = type, .reg = f->nloc[bank]++, .born = f->marks};
    if (f->nloc[bank] > f->maxloc[bank])
        f->maxloc[bank] = f->nloc[bank];
    return debug_local(c, l, f->code.n) ? l : NULL;
}

// s re do ( whole str, group str ... ) body end rex.with_match (or fail): the leftmost match,
// once; s re buf do ( whole str, ... gives str ) body end rex.replace_by (gives n int or fail):
// every match replaced in the buffer by what the block gives (RFC-0011 sections 4.2 and 4.3).
static bool rex_block(comp *c, name user, sig *bs, uint32_t line, uint32_t column) {
    fn *f = c->f;
    const bool by = ends_with_word(user, "replace_by");
    name real;
    const name module = {user.text, (uint32_t)(user.length - sizeof "with_match")}; // both words are 10 bytes
    if (!module_of(c, module, &real) || !name_is(real, "rex"))
        return error_at(c, PINAX_ERR_NOT_FOUND, line, column, "with_match and replace_by are procedures of rex");
    const globalsym *g = NULL;
    uint32_t         gi = 0;
    if (by && !need_coll(c, &g, &gi))
        return false;
    if (!need(c, 2) || f->stack[f->depth - 2].type != TY_STR || f->stack[f->depth - 1].type != TY_REGEX ||
        (g && g->kind != GK_BUFFER))
        return error_at(c, PINAX_ERR_TYPE, line, column,
                        by ? "replace_by takes a str, a regex and a buffer before its block: s re buf do ... end rex.replace_by"
                           : "with_match takes a str and a regex before its block: s re do ... end rex.with_match");
    if (bs->fails || bs->n_in < 1 || bs->n_in > 1 + PNX_PTN_CAPS || bs->n_out != (by ? 1 : 0) ||
        (by && bs->out[0] != TY_STR))
        return error_at(c, PINAX_ERR_TYPE, line, column,
                        by ? "the block of replace_by is (whole str, group str ... gives str)"
                           : "the block of with_match is (whole str, group str ...) and gives nothing");
    for (uint32_t k = 0; k < bs->n_in; ++k) {
        if (bs->in[k] != TY_STR || (k > 0 && !sig_in_name(bs, k).length))
            return error_at(c, PINAX_ERR_TYPE, line, column, "the whole match and the groups are str parameters, the groups named");
    }
    if (!settle(c, f->depth - 2) || !settle(c, f->depth - 1))
        return false;
    const uint32_t rs = slot_of(c, f->depth - 2), rre = slot_of(c, f->depth - 1);
    f->stack[f->depth - 2].hidden = f->stack[f->depth - 1].hidden = true;
    uint8_t hidden = 2;
    // the flag that says the word did its work; for replace_by the count, the place reached and
    // the text between
    if (!push_slot(c, TY_INT) || (by && (!push_slot(c, TY_INT) || !push_slot(c, TY_INT) || !push_slot(c, TY_STR))))
        return false;
    hidden += by ? 4 : 1;
    for (uint32_t k = 1; k <= (by ? 4u : 1u); ++k)
        f->stack[f->depth - k].hidden = true;
    // the count lowest: it moves down to where the result goes, under the flag
    const uint32_t count = by ? slot_of(c, f->depth - 4) : 0, place = by ? slot_of(c, f->depth - 3) : 0,
                   ok = slot_of(c, f->depth - (by ? 2 : 1)), between = by ? slot_of(c, f->depth - 1) : 0;
    if (emit(c, PNX_ABX(PNX_LOADI, ok, by ? 1 : 0)) == NONE ||
        (by && (emit(c, PNX_ABX(PNX_LOADI, count, 0)) == NONE || emit(c, PNX_ABX(PNX_LOADI, place, 0)) == NONE)) ||
        !settle_all(c))
        return false;
    block *b = open_block(c, B_DO);
    if (!b)
        return false;
    b->use = by ? USE_BY : USE_WITH;
    b->n_hidden = hidden;
    b->user = user;
    b->acc = (uint8_t)ok;
    b->cur = (uint8_t)count;
    b->val = (uint8_t)between;
    b->lim = (uint8_t)rre;
    b->stem = (uint8_t)place; // replace_by: the place reached
    b->idx = (uint8_t)rs;
    b->dst = gi;
    b->full = NONE;
    b->floor_mark = f->floor;
    b->elem_local = NONE;
    f->floor = f->depth;
    b->head = f->code.n;
    f->def_at = NONE;
    uint32_t reg;
    if (sig_in_name(bs, 0).length) {
        const local *l = new_local(c, sig_in_name(bs, 0), TY_STR);
        if (!l)
            return false;
        reg = l->reg;
    } else {
        if (!push_slot(c, TY_STR))
            return false;
        reg = slot_of(c, f->depth - 1);
    }
    if (by) { // the text before the match into the buffer; none left: to the end
        if (emit(c, PNX_ABC(PNX_XSTEP, place, between, rs)) == NONE || emit(c, rre) == NONE || !jump_later(c, &b->exits) ||
            emit(c, PNX_ABX(PNX_BCAT, between, gi)) == NONE || !jump_later(c, &b->full) ||
            emit(c, PNX_ABC(PNX_XCAPI, reg, 0, 0)) == NONE)
            return false;
    } else if (emit(c, PNX_ABC(PNX_XMATCH, reg, rs, rre)) == NONE || !jump_later(c, &b->exits) ||
               emit(c, PNX_ABX(PNX_LOADI, ok, 1)) == NONE) {
        return false;
    }
    for (uint32_t k = 1; k < bs->n_in; ++k) {
        const local *l = new_local(c, sig_in_name(bs, k), TY_STR);
        if (!l || emit(c, PNX_ABC(PNX_XCAPI, l->reg, 0, k)) == NONE)
            return false;
    }
    for (uint32_t k = b->locals_mark; k < f->n_locals; ++k) { // they hold their values from here
        if (f->locals[k].drec != NONE)
            ((dlocal *)f->dlocals.ptr)[f->locals[k].drec].from = f->code.n;
    }
    f->def_at = NONE;
    return true; // the current token is the first of the body
}

static bool end_rex_block(comp *c, block *b) {
    fn *f = c->f;
    const bool by = b->use == USE_BY;
    if (!f->dead) {
        uint32_t made = 0;
        if (by) { // the text the block made
            if (f->depth != (uint32_t)b->in.depth + 1 || f->stack[f->depth - 1].type != TY_STR)
                return type_error(c, "the block of replace_by leaves one str: what the match becomes");
            if (!settle(c, f->depth - 1))
                return false;
            made = slot_of(c, f->depth - 1);
            --f->depth;
        }
        if (!settle_all(c))
            return false;
        if (f->depth == b->out.depth && !same_turn(c, b))
            return false;
        if (!same_stack(f, &b->in))
            return type_error(c, "this block must leave the stack as it found it");
        if (!same_owns(c, b, b->owns_in))
            return false;
        if (by) { // the new text, the code point kept after an empty match, once more
            const uint32_t kept = top_slot(c, BANK_S, 1);
            if (emit(c, PNX_ABX(PNX_BCAT, made, b->dst)) == NONE || !jump_later(c, &b->full) ||
                emit(c, PNX_ABC(PNX_XCAPI, kept, 0, 10)) == NONE || emit(c, PNX_ABX(PNX_BCAT, kept, b->dst)) == NONE ||
                !jump_later(c, &b->full) || emit(c, PNX_ABC(PNX_ADDI, b->cur, b->cur, 1)) == NONE ||
                !loop_back(c, b->head, b->cur, 0))
                return false;
        }
    }
    land(c, &b->exits);
    if (by) { // what follows the last match, then the end
        uint32_t over = NONE;
        const uint32_t tail = top_slot(c, BANK_S, 1);
        if (emit(c, PNX_ABC(PNX_SSKIP, tail, b->idx, b->stem)) == NONE || emit(c, PNX_ABX(PNX_BCAT, tail, b->dst)) == NONE || !jump_later(c, &b->full) || !jump_later(c, &over))
            return false;
        land(c, &b->full);
        if (emit(c, PNX_ABX(PNX_LOADI, b->acc, 0)) == NONE)
            return false;
        land(c, &over);
    }
    close_scope(f, b);
    f->floor = b->floor_mark;
    const block done = *b;
    --f->n_blocks;
    restore(f, &done.in);
    restore_owns(f, done.owns_in, done.locals_mark);
    f->dead = false;
    f->depth -= done.n_hidden;
    if (!advance(c)) // past the end
        return false;
    if (c->tok.kind != PNX_T_PATH || !name_eq(tok_name(c), done.user))
        return syntax(c, "the procedure that uses the block is expected right after its end");
    if (!settle_all(c))
        return false;
    f->def_at = NONE;
    if (!by)
        return emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_NOT_FOUND)) != NONE &&
               emit(c, PNX_ABC(PNX_JNEI, done.acc, 0, 1)) != NONE && guard_op(c, TY_NONE);
    const uint32_t to = top_slot(c, BANK_I, 1);
    return move_slot(c, TY_INT, to, done.cur) && emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_FULL)) != NONE &&
           emit(c, PNX_ABC(PNX_JNEI, done.acc, 0, 1)) != NONE && guard_op(c, TY_INT);
}

// stem do [ ( params ) ] body end each | fold      count do body end times
// RFC-0033: do NAME end with no signature, NAME a word defined with `word` (here or exported by a module
// in use), is that word itself. The current token is the one after `do`; *done says it was taken.

// ref NAME : the value of a procedure of the program, not a call (RFC-0049). `ref` takes the next
// token as a name, as `to` does, so nothing ends it.
static bool ref_value(comp *c) {
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_NAME && c->tok.kind != PNX_T_PATH)
        return name_due(c, "ref is followed by the name of a procedure");
    const name n = tok_name(c);
    uint32_t   index = NONE;
    if (c->tok.kind == PNX_T_NAME) {
        if (!find_word(c, n, &index)) {
            if (find_fwd(c, n, NULL))
                return type_error(c, "a procedure declared with forward is given as a value only after its definition");
            return type_error(c, "ref names a procedure of the program");
        }
    } else {
        uint32_t dot = 0;
        while (n.text[dot] != '.')
            ++dot;
        name real;
        const uint32_t m = module_of(c, (name){n.text, dot}, &real) ? source_module(c, real) : NONE;
        if (m != NONE)
            index = name_first(c, &c->ix_words, &c->words, sizeof(wordsym), (name){n.text + dot + 1, n.length - dot - 1}, 0,
                               c->base.words, wordsym_from, m);
        if (m == NONE || index == NONE)
            return type_error(c, "ref names a procedure of the program");
    }
    if (c->data_only)
        return syntax(c, "a data source holds no blocks");
    if (((const wordsym *)c->words.ptr + index)->inl) // RFC-0063
        return type_error(c, "an inline procedure is not a value: it is expanded where it is called");
    tid type;
    if (!block_type(c, &((const wordsym *)c->words.ptr + index)->sig, &type))
        return false;
    // the value is the number plus one, so that a cell nothing was written to (0) holds none, and calling it is a fault (RFC-0055)
    return push(c, (entry){.type = type, .kind = E_CONST, .value = (int64_t)index + 1}) && advance(c);
}

static bool do_block(comp *c) {
    fn *f = c->f;
    name user, dst_name;
    const bool is_def = is_word(c, PNX_KW_def); // def SIG do ... end : a block value with its own signature
    if (!scan_user(c, &user, &dst_name, is_def))
        return false;
    const uint32_t inl = inline_named(c, user); // do (list) ... end NAME : NAME an inline procedure (RFC-0063)
    if (inl != NONE) {
        if (is_def)
            return syntax(c, "an inline procedure takes a block written right before it, do ... end NAME, not a block value");
        return inline_block_call(c, inl);
    }
    if (!is_def && block_adapter_id(user) && f->depth > f->floor &&
        (f->stack[f->depth - 1].type == TY_STEM || f->stack[f->depth - 1].type == TY_COLL))
        return capture_adapter_block(c, user); // filter, map, skip_while, head_while (RFC-0050)
    const pnx_token at = c->tok;
    sig bs = {0};
    if (!advance(c))
        return false;
    const bool bare = !is_def && c->tok.kind != PNX_T_LPAREN;
    if (is_def) {
        if (!parse_sig(c, &bs, PNX_KW_do))
            return false;
        if (!advance(c)) // past do
            return false;
    } else if (!bare) {
        return syntax(c, "a block takes its names with to: do to x ... end; a value with a signature is def str, str gives bool do ... end");
    }
    // `do to p ... end each`: the names the block takes are written as `to` at its start (RFC-0049);
    // the types are the combining word's and are filled in below. The last pushed is bound first.
    name     binders[MAX_PARAMS] = {{0}};
    uint32_t n_binders = 0;
    if (bare && !name_is(user, "times") && is_word(c, PNX_KW_to)) {
        while (is_word(c, PNX_KW_to)) {
            if (n_binders == MAX_PARAMS)
                return syntax(c, "a block binds too many names");
            if (!advance(c))
                return false;
            if (c->tok.kind != PNX_T_NAME)
                return name_due(c, "to is followed by the name the block takes");
            binders[n_binders++] = tok_name(c);
            if (!advance(c))
                return false;
        }
    }
    if (user.length && (ends_with_word(user, "with_match") || ends_with_word(user, "replace_by"))) {
        if (n_binders) { // the whole match and the groups, all str
            const bool replace = ends_with_word(user, "replace_by");
            bs.n_in  = (uint8_t)n_binders;
            bs.named = true;
            for (uint32_t k = 0; k < n_binders; ++k)
                bs.in[k] = TY_STR;
            if (replace) {
                bs.n_out  = 1;
                bs.out[0] = TY_STR;
            }
            bs.names = arena_alloc(c, sizeof(signames) + sizeof(name) * ((size_t)bs.n_in + 2u));
            if (!bs.names)
                return false;
            bs.names->n_in = bs.n_in;
            for (uint32_t k = 0; k < n_binders; ++k)
                bs.names->all[k] = binders[n_binders - 1 - k];
            __builtin_memset(bs.names->all + bs.n_in, 0, sizeof(name) * 2u);
        }
        return rex_block(c, user, &bs, at.line, at.column);
    }
    static const char *const users[] = {"times", "each",       "fold",     "count",      "any",
                                        "all",   "first",      "each_index", "map_into", "filter_into"};
    bool expanded = false;
    for (size_t k = 0; k < sizeof users / sizeof users[0]; ++k)
        expanded = expanded || name_is(user, users[k]);
    if (!expanded) {
        c->bare_block = bare;
        return value_block(c, &bs, at.line, at.column);
    }
    if (bs.fails)
        return error_at(c, PINAX_ERR_SYNTAX, at.line, at.column, "a block that can fail is not supported yet");
    const bool has_stem = f->depth > f->floor && bank_of(f->stack[f->depth - 1].type) == BANK_NONE;
    uint8_t  use, kind = STEM_TIMES, cur = 0, lim = 0, hidden = 0;
    uint16_t src = 0;
    tid     element = TY_INT, walk = TY_INT; // the element's type, and the type the rail walks (a map may change it)
    if (name_is(user, "times")) {
        use = USE_TIMES;
        if (has_stem || !need(c, 1) || f->stack[f->depth - 1].type != TY_INT)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "times takes a count: n do ... end times");
        if (bs.n_in || bs.n_out)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "the block of times takes and gives nothing");
        if (!settle(c, f->depth - 1))
            return false;
        f->stack[f->depth - 1].hidden = true;
        cur = (uint8_t)slot_of(c, f->depth - 1);
        hidden = 1;
    } else if (name_is(user, "each") || name_is(user, "fold") || name_is(user, "count") || name_is(user, "any") ||
               name_is(user, "all") || name_is(user, "first") || name_is(user, "each_index") ||
               name_is(user, "map_into") || name_is(user, "filter_into")) {
        use = name_is(user, "map_into") ? USE_MAP : name_is(user, "filter_into") ? USE_FILTER
            : name_is(user, "each") ? USE_EACH : name_is(user, "fold") ? USE_FOLD : name_is(user, "count") ? USE_COUNT
            : name_is(user, "any") ? USE_ANY : name_is(user, "all") ? USE_ALL : name_is(user, "first") ? USE_FIRST
                                                                                                    : USE_EACH_INDEX;
        if (!has_stem)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column,
                            "this combining procedure needs a rail before its block (for example lo hi range)");
        c->pool_each = use == USE_EACH;
        c->ad_ok = true;
        const uint32_t param = use == USE_FOLD ? 1 : 0; // the name the final block gives the element, when it gives one
        c->probe_name = n_binders > param ? binders[n_binders - 1 - param] : (name){0};
        c->probe_acc  = use == USE_FOLD && n_binders >= 2 ? binders[n_binders - 1] : (name){0};
        if (!stem_begin(c, &kind, &cur, &lim, &src, &hidden, &element))
            return false;
        walk = c->walk_t;
        bool block_adapter = false;
        for (uint32_t k = 0; k < c->ab_n; ++k)
            block_adapter = block_adapter || c->ab_kind[k] >= AD_FILTER;
        if (c->el_n > 1 && (use != USE_EACH || block_adapter))
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column,
                            "a rail of several values at a time (zip, toml.items, md.blocks ...) is taken by each, with no block adapter: ... do to b to a ... end each");
        if ((c->ad_any || c->ab_n) && use == USE_EACH_INDEX)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "each_index does not count along an adapted rail yet");
    } else {
        return error_at(c, PINAX_ERR_SYNTAX, at.line, at.column,
                        "this block is used by a procedure the compiler does not expand yet");
    }
    if (bare && use != USE_TIMES) {
        const uint32_t base = c->el_n > 1 ? c->el_n : use == USE_EACH_INDEX || use == USE_FOLD ? 2u : 1u;
        const bool     rex  = kind == STEM_REX && use != USE_EACH_INDEX;
        // a block of fold or each_index must name what it takes; the others may leave the element on the stack
        if (n_binders ? (n_binders < base || (rex ? n_binders > base + PNX_PTN_CAPS : n_binders != base))
                      : (use == USE_FOLD || use == USE_EACH_INDEX))
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column,
                            base == 2 ? "this block binds two names: to i to x" : "this block binds one name: to x");
        const uint32_t acc_at = f->depth - hidden - 1;
        const tid      acc    = use == USE_FOLD && f->depth - f->floor >= (uint32_t)hidden + 1 ? f->stack[acc_at].type : TY_NONE;
        tid            in[MAX_PARAMS];
        for (uint32_t k = 0; k < n_binders; ++k)
            in[k] = TY_STR; // the groups of a rex stem
        if (n_binders) {
            if (use == USE_EACH_INDEX) {
                in[0] = element, in[1] = TY_INT;
            } else if (c->el_n > 1) {
                for (uint32_t k = 0; k < c->el_n; ++k)
                    in[k] = c->el_t[k];
            } else if (use == USE_FOLD) {
                in[0] = acc, in[1] = element;
            } else {
                in[0] = element;
            }
            bs.n_in  = (uint8_t)n_binders;
            bs.named = true;
            for (uint32_t k = 0; k < n_binders; ++k)
                bs.in[k] = in[k];
        }
        if (use == USE_FOLD) {
            bs.n_out  = 1;
            bs.out[0] = acc;
        } else if (use != USE_EACH && use != USE_EACH_INDEX && use != USE_MAP) {
            bs.n_out  = 1;
            bs.out[0] = TY_BOOL;
        }
        if (n_binders) {
            bs.names = arena_alloc(c, sizeof(signames) + sizeof(name) * ((size_t)bs.n_in + 2u));
            if (!bs.names)
                return false;
            bs.names->n_in = bs.n_in;
            for (uint32_t k = 0; k < n_binders; ++k)
                bs.names->all[k] = binders[n_binders - 1 - k];
            __builtin_memset(bs.names->all + bs.n_in, 0, sizeof(name) * 2u);
        }
    }
    // rex.matches: after the whole match the block may take the groups, named str parameters
    // (RFC-0011 section 4.2); here they are left out of the checks and bound below
    const sig full = bs;
    uint32_t  groups = 0;
    if (kind == STEM_REX && bs.n_in > (use == USE_FOLD ? 2u : 1u)) {
        const uint32_t first = use == USE_FOLD ? 2 : 1;
        groups = bs.n_in - first;
        if (groups > PNX_PTN_CAPS || use == USE_EACH_INDEX || use == USE_MAP || use == USE_FILTER)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column,
                            "the block of rex.matches takes the whole match and at most nine groups (each, fold, count ...)");
        for (uint32_t k = first; k < bs.n_in; ++k) {
            if (bs.in[k] != TY_STR || !sig_in_name(&bs, k).length)
                return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "the groups are named str parameters");
        }
        bs.n_in = (uint8_t)first;
    }
    uint32_t init = NONE, dst = NONE;
    if (use == USE_MAP || use == USE_FILTER) { // the list the results are pushed into
        const local *dl = find_local(f, dst_name); // or one a collection parameter names
        dst = dl && is_ref(dl->type) ? REF_GLOBAL + dl->reg : dl ? NONE : find_global(c, dst_name);
        const globalsym *g = dst == NONE ? NULL : gsym(c, dst);
        // filter_into a list of records: the rows that pass are copied, from a list or an array
        // of the same record
        const uint32_t from = is_row(element) ? row_global(element) : NONE;
        if (from != NONE && from >= REF_GLOBAL && dst >= REF_GLOBAL && dst != NONE && g && g->record != NONE)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column,
                            "filter_into does not copy rows between two tables parameters name; walk one and add_row");
        const bool rows = g && g->kind == GK_LIST && g->record != NONE && use == USE_FILTER && from != NONE &&
                          gsym(c, from)->record == g->record &&
                          gsym(c, from)->kind != GK_POOL;
        if (!g || (g->kind != GK_LIST && g->kind != GK_ARRAY) || (g->record != NONE && !rows))
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column,
                            g && g->kind == GK_LIST && g->record != NONE
                                ? "filter_into fills a list of records from a list or an array of the same record"
                            : g && g->record != NONE ? "an array of records is not filled by filter_into; a list is"
                                                     : "map_into and filter_into fill a list or an array of values: "
                                                       "... end names map_into");
        if (bare && use == USE_MAP) {
            bs.n_out  = 1;
            bs.out[0] = g->type;
        }
        if (rows) {
            if (bs.n_out != 1 || bs.n_in > 1 || (bs.n_in == 1 && bs.in[0] != element) || bs.out[0] != TY_BOOL)
                return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "the block of filter_into is (x T gives bool)");
        } else if (bs.n_out != 1 || bs.n_in > 1 || (bs.n_in == 1 && bs.in[0] != element) ||
            bs.out[0] != (use == USE_MAP ? g->type : TY_BOOL) || (use == USE_FILTER && element != g->type))
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column,
                            use == USE_MAP ? "the block of map_into is (x T gives U): T the element's type, U the list's"
                                           : "the block of filter_into is (x T gives bool), and the list holds T");
    } else if (use == USE_EACH) {
        if (bs.n_out || bs.n_in > (c->el_n > 1 ? c->el_n : 1u) || (bs.n_in >= 1 && bs.in[0] != element) ||
            (c->el_n > 1 && bs.n_in != c->el_n))
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "the block of each takes one element and gives nothing");
    } else if (use == USE_FOLD) {
        init = f->depth - hidden - 1;
        if (f->depth - f->floor < (uint32_t)hidden + 1 || f->stack[init].type == TY_STEM)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "fold takes a first value before the rail");
        const tid acc = f->stack[init].type;
        if (bs.n_in != 2 || !bs.named || bs.n_out != 1 || bs.in[0] != acc || bs.out[0] != acc || bs.in[1] != element)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column,
                            "the block of fold is (acc U, x T gives U): U the first value's type, T the element's");
    } else if (use == USE_EACH_INDEX) {
        if (bs.n_out || bs.n_in != 2 || !bs.named || bs.in[0] != element || bs.in[1] != TY_INT)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "the block of each_index is (x T, i int)");
    } else if (use != USE_TIMES) { // count, any, all, first: a test of one element
        if (bs.n_out != 1 || bs.out[0] != TY_BOOL || bs.n_in > 1 || (bs.n_in == 1 && bs.in[0] != element))
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "this block takes one element and gives a bool");
    }
    // ... into an array: the cells written so far and the array's length, below the flag
    uint8_t fill = 0, room = 0;
    if (dst != NONE && gsym(c, dst)->kind == GK_ARRAY) {
        if (!push_slot(c, TY_INT) || !push_slot(c, TY_INT))
            return false;
        f->stack[f->depth - 2].hidden = f->stack[f->depth - 1].hidden = true;
        fill = (uint8_t)slot_of(c, f->depth - 2);
        room = (uint8_t)slot_of(c, f->depth - 1);
        hidden += 2;
        if (emit(c, PNX_ABX(PNX_LOADI, fill, 0)) == NONE || emit(c, PNX_ABX(PNX_GLEN, room, dst)) == NONE)
            return false;
    }
    // what the word keeps while the block runs, above the operands of the stem
    uint8_t keep = 0, val = 0, idx = cur;
    if (use == USE_COUNT || use == USE_ANY || use == USE_ALL || use == USE_FIRST || use == USE_MAP ||
        use == USE_FILTER || (use == USE_EACH_INDEX && (kind == STEM_RANGE || stem_takes(kind)))) {
        if (!push_slot(c, use == USE_COUNT || use == USE_EACH_INDEX ? TY_INT : TY_BOOL))
            return false;
        f->stack[f->depth - 1].hidden = true;
        keep = (uint8_t)slot_of(c, f->depth - 1);
        if (emit(c, PNX_ABX(PNX_LOADI, keep, use == USE_ALL || use == USE_MAP || use == USE_FILTER)) == NONE)
            return false;
        ++hidden;
        if (use == USE_EACH_INDEX)
            idx = keep;
    }
    if (use == USE_FIRST || use == USE_FILTER) {
        if (!push_slot(c, element))
            return false;
        f->stack[f->depth - 1].hidden = true;
        val = (uint8_t)slot_of(c, f->depth - 1);
        ++hidden;
        // a value from the start, so that the word reads none it did not write when nothing is found
        if (emit(c, bank_of(element) == BANK_S ? PNX_ABC(PNX_RMARK, val, 0, 0) : PNX_ABX(PNX_LOADI, val, 0)) == NONE)
            return false;
    }
    if (!settle_all(c))
        return false;
    block *b = open_block(c, B_DO);
    if (!b)
        return false;
    b->val = val;
    b->idx = idx;
    b->element = element;
    if (use != USE_FOLD)
        b->acc = keep;
    b->use = use;
    b->stem = kind;
    b->cur = cur;
    b->lim = lim;
    b->n_hidden = hidden;
    b->user = user;
    b->stride = c->ad_any ? c->ad_stride : 0xff;
    b->krev = c->ad_any ? c->ad_krev : 0xff;
    b->rtmp = c->ad_tmp;
    b->dst = dst;
    b->dst_name = dst_name;
    b->full = NONE;
    b->fill = fill;
    b->room = room;
    b->floor_mark = f->floor;
    f->floor = f->depth;
    if (use == USE_FOLD) {
        const local *acc = new_local(c, sig_in_name(&bs, 0), bs.in[0]);
        if (!acc || !move_slot(c, acc->type, acc->reg, slot_of(c, init)))
            return false;
        b->acc = acc->reg;
        b->acc_type = acc->type;
    }
    abset ab;
    if (!ab_init(c, &ab))
        return false;
    uint32_t ent_reg = 0; // json: whether the container has been entered
    if (kind == STEM_JSON_I || kind == STEM_JSON_M) {
        local *e = new_local(c, (name){0}, TY_INT);
        if (!e || emit(c, PNX_ABX(PNX_LOADI, e->reg, 0)) == NONE)
            return false;
        ent_reg = e->reg;
    }
    b->head = f->code.n;
    b->elem_local = NONE;
    f->def_at = NONE;
    // where the element goes: a named parameter, or the stack
    uint32_t reg = 0;
    if (use != USE_TIMES) {
        const uint32_t param = use == USE_FOLD ? 1 : 0;
        if (bs.n_in > param && sig_in_name(&bs, param).length) {
            const local *l = new_local(c, sig_in_name(&bs, param), element);
            if (!l)
                return false;
            reg = l->reg;
            if (kind == STEM_RANGE && !c->ad_any && !c->ab_n)
                b->elem_local = (uint32_t)(l - f->locals);
        } else {
            if (!push_slot(c, element))
                return false;
            reg = slot_of(c, f->depth - 1);
        }
    }
    uint32_t fetch = reg; // where the rail's element is taken: when a map changes its type, a local of the walk's type
    if (use != USE_TIMES && walk != element) {
        const local *l = new_local(c, (name){0}, walk);
        if (!l)
            return false;
        fetch = l->reg;
    }
    uint32_t zip_reg = 0, xreg[3] = {0, 0, 0}; // the other values of an element: their names
    for (uint32_t k = 1; k < c->el_n; ++k) {
        const local *lb = new_local(c, sig_in_name(&bs, k), c->el_t[k]);
        if (!lb)
            return false;
        xreg[k] = lb->reg;
    }
    zip_reg = xreg[1];
    b->stubs = NONE;
    b->fails_rail = kind == STEM_TOML || kind == STEM_MD || kind == STEM_JSON_I || kind == STEM_JSON_M || kind == STEM_SQL;
    b->end_zero = kind == STEM_JSON_I || kind == STEM_JSON_M || kind == STEM_SQL;
    if (b->fails_rail) {
        local *l1 = new_local(c, (name){0}, TY_INT), *l2 = new_local(c, (name){0}, TY_INT), *l3 = new_local(c, (name){0}, TY_INT);
        if (!l1 || !l2 || !l3)
            return false;
        b->fl = (uint8_t)l1->reg;
        b->ft = (uint8_t)l2->reg;
        b->ft2 = (uint8_t)l3->reg;
    }
    if (stem_takes(kind) && !ab_pre(c, &ab, &b->exits))
        return false;
    if (kind == STEM_SQL) { // a step of the statement: a row, or the end of the rows; the engine's failure is the rail's
        if (use != USE_EACH)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "a rail that can fail is taken by each: ... end each or_fail");
        sig s;
        if (!host_sig(c, &c->st->hosts[c->sql_host], &s))
            return false;
        uint32_t import = NONE;
        const uint32_t *all = c->imports.ptr;
        for (uint32_t k = 0; k < c->imports.n; ++k)
            import = all[k] == c->sql_host ? k : import;
        if (import == NONE) {
            uint32_t *slot = vec_push(c, &c->imports, sizeof(uint32_t));
            if (!slot)
                return false;
            *slot = c->sql_host;
            import = c->imports.n - 1;
        }
        if (!push_slot(c, s.in[0]) || !move_slot(c, s.in[0], slot_of(c, f->depth - 1), src))
            return false;
        uint32_t base[2], in[2], out[2];
        if (!call_args(c, &s, base, false) || !settle_all(c))
            return false;
        count_sig(&s, in, out);
        (void)top_slot(c, BANK_I, in[0] + out[0]);
        (void)top_slot(c, BANK_S, in[1] + out[1]);
        if (!check_before_call(c) || emit(c, PNX_ABC(PNX_HCALLF, base[BANK_I], base[BANK_S], 0)) == NONE ||
            emit(c, import) == NONE || !jump_later(c, &b->stubs) || !push_results(c, &s, base, in, true))
            return false;
        entry verdict;
        if (!pop_cond(c, &verdict) || !settle_all(c) || !cond_jump(c, &verdict, 1) || !jump_later(c, &b->exits) ||
            emit(c, PNX_ABC(PNX_MOVI, fetch, cur, 0)) == NONE || emit(c, PNX_ABC(PNX_ADDI, cur, cur, 1)) == NONE)
            return false;
    } else if (kind == STEM_JSON_I || kind == STEM_JSON_M) {
        if (use != USE_EACH)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "a rail that can fail is taken by each: ... end each or_fail");
        const bool members = kind == STEM_JSON_M;
        local *ia = new_local(c, (name){0}, TY_INT);
        local *s0 = new_local(c, (name){0}, TY_STR), *s1 = new_local(c, (name){0}, TY_STR);
        local *s2 = members ? new_local(c, (name){0}, TY_STR) : s1;
        if (!ia || !s0 || !s1 || !s2)
            return false;
        uint32_t over = NONE;
        // the first turn enters the container the path names; the later ones go on from `src`
        if (emit(c, PNX_ABC(PNX_JEQI, ent_reg, 0, 1)) == NONE || !jump_later(c, &over))
            return false;
        if ((c->json_has_path ? emit(c, PNX_ABC(PNX_MOVS, s0->reg, c->json_path, 0)) : emit(c, PNX_ABC(PNX_RMARK, s0->reg, 0, 0))) == NONE ||
            emit(c, PNX_ABC(PNX_MOVS, s1->reg, src, 0)) == NONE ||
            emit(c, PNX_ABC(PNX_TXTF, ia->reg, s0->reg, members ? PNX_TXW_JSON_ENTER_O : PNX_TXW_JSON_ENTER_A)) == NONE ||
            !jump_later(c, &b->stubs) || emit(c, PNX_ABC(PNX_MOVS, src, s0->reg, 0)) == NONE ||
            emit(c, PNX_ABX(PNX_LOADI, ent_reg, 1)) == NONE)
            return false;
        land(c, &over);
        if (emit(c, PNX_ABC(PNX_MOVS, s0->reg, src, 0)) == NONE ||
            emit(c, PNX_ABC(PNX_TXTF, ia->reg, s0->reg, members ? PNX_TXW_JSON_MEMBER : PNX_TXW_JSON_ITEM)) == NONE ||
            !jump_later(c, &b->stubs))
            return false;
        if (members) { // key, kind, value; the rest
            if (emit(c, PNX_ABC(PNX_MOVS, reg, s0->reg, 0)) == NONE || emit(c, PNX_ABC(PNX_MOVI, xreg[1], ia->reg, 0)) == NONE ||
                emit(c, PNX_ABC(PNX_MOVS, xreg[2], s1->reg, 0)) == NONE || emit(c, PNX_ABC(PNX_MOVS, src, s2->reg, 0)) == NONE)
                return false;
        } else { // kind, value; the rest
            if (emit(c, PNX_ABC(PNX_MOVI, reg, ia->reg, 0)) == NONE || emit(c, PNX_ABC(PNX_MOVS, xreg[1], s0->reg, 0)) == NONE ||
                emit(c, PNX_ABC(PNX_MOVS, src, s1->reg, 0)) == NONE)
                return false;
        }
    } else if (kind == STEM_TOML || kind == STEM_MD) {
        if (use != USE_EACH)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column, "a rail that can fail is taken by each: ... end each or_fail");
        const bool toml = kind == STEM_TOML;
        local *ia = new_local(c, (name){0}, TY_INT);
        local *ib = toml ? ia : new_local(c, (name){0}, TY_INT); // md: kind and level, in two registers
        local *s0 = new_local(c, (name){0}, TY_STR), *s1 = new_local(c, (name){0}, TY_STR);
        local *s2 = toml ? new_local(c, (name){0}, TY_STR) : s1;
        if (!ia || !ib || !s0 || !s1 || !s2)
            return false;
        const uint32_t sub = toml ? PNX_TXW_TOML_NEXT : PNX_TXW_MD_NEXT;
        if (emit(c, PNX_ABC(PNX_MOVS, s0->reg, src, 0)) == NONE || emit(c, PNX_ABC(PNX_TXTF, ia->reg, s0->reg, sub)) == NONE ||
            !jump_later(c, &b->stubs))
            return false;
        if (toml) { // kind, key, value; the rest stays in the text
            if (emit(c, PNX_ABC(PNX_MOVI, reg, ia->reg, 0)) == NONE || emit(c, PNX_ABC(PNX_MOVS, xreg[1], s0->reg, 0)) == NONE ||
                emit(c, PNX_ABC(PNX_MOVS, xreg[2], s1->reg, 0)) == NONE || emit(c, PNX_ABC(PNX_MOVS, src, s2->reg, 0)) == NONE)
                return false;
        } else { // kind, level, text; the rest
            if (emit(c, PNX_ABC(PNX_MOVI, reg, ia->reg, 0)) == NONE || emit(c, PNX_ABC(PNX_MOVI, xreg[1], ia->reg + 1, 0)) == NONE ||
                emit(c, PNX_ABC(PNX_MOVS, xreg[2], s0->reg, 0)) == NONE || emit(c, PNX_ABC(PNX_MOVS, src, s1->reg, 0)) == NONE)
                return false;
        }
    } else if (stem_takes(kind)) { // takes the next piece, or leaves when none is left
        if (!stem_take(c, kind, fetch, src, cur, lim) || !jump_later(c, &b->exits))
            return false;
    } else {
        // go on while cur < lim (for times: while the count is at least 1), then fetch the element
        if (emit(c, use == USE_TIMES ? PNX_ABC(PNX_JGEI, cur, 1, 1) : PNX_ABC(PNX_JLT, cur, lim, 1)) == NONE ||
            !jump_later(c, &b->exits))
            return false;
        uint32_t at_cur = cur;
        if (use != USE_TIMES && b->krev != 0xff) { // a reversed rail: the element of the turn is K - cur
            if (emit(c, PNX_ABC(PNX_SUB, b->rtmp, b->krev, cur)) == NONE)
                return false;
            at_cur = b->rtmp;
        }
        if (use != USE_TIMES && !stem_element(c, kind, fetch, at_cur, src))
            return false;
        if (kind == STEM_ZIP && !zip_element(c, 1, zip_reg, at_cur)) // both sides at the same place, reversed or not
            return false;
    }
    tid ended = walk;
    if (ab.n && !ab_run(c, &ab, fetch, &ended, reg, element, &b->nexts, &b->exits))
        return false;
    if (ended != element) // the probe saw another type: the blocks read a name differently now (the final block's)
        return error_at(c, PINAX_ERR_TYPE, at.line, at.column,
                        "the block of map reads the name the final block gives the element; give it its own name: do to y ... end map");
    for (uint32_t k = 0; k < groups; ++k) { // the groups of this match
        const local *l = new_local(c, sig_in_name(&full, (use == USE_FOLD ? 2u : 1u) + k), TY_STR);
        if (!l || emit(c, PNX_ABC(PNX_XCAPI, l->reg, 0, k + 1)) == NONE)
            return false;
    }
    if (use == USE_EACH_INDEX) {
        const local *l = new_local(c, sig_in_name(&bs, 1), TY_INT);
        if (!l || emit(c, PNX_ABC(PNX_MOVI, l->reg, idx, 0)) == NONE)
            return false;
    }
    if ((use == USE_FIRST || use == USE_FILTER) && !move_slot(c, element, val, reg))
        return false; // kept, in case this is the one
    for (uint32_t k = b->locals_mark; k < f->n_locals; ++k) { // they hold their values from here
        if (f->locals[k].drec != NONE)
            ((dlocal *)f->dlocals.ptr)[f->locals[k].drec].from = f->code.n;
    }
    f->def_at = NONE;
    return true;
}

// The value in register `value` written to the next cell of the array a map_into or a
// filter_into fills; when every cell is written, the jump to the block's failure is taken.
static bool array_put(comp *c, block *b, uint32_t value) {
    const globalsym *g = gsym(c, b->dst);
    if (emit(c, PNX_ABC(PNX_JLT, b->fill, b->room, 1)) == NONE || !jump_later(c, &b->full))
        return false;
    if (g->strcap) { // the bytes are copied into the cell
        const uint32_t row = top_slot(c, BANK_I, 1);
        if (emit_g(c, PNX_ROW, row, b->fill, b->dst) == NONE || emit(c, PNX_ABC(PNX_FSETS, value, row, 0)) == NONE ||
            emit(c, PNX_FIELD(b->dst, 0, g->strcap)) == NONE)
            return false;
    } else if (emit_g(c, PNX_ASET, value, b->fill, b->dst) == NONE) {
        return false;
    }
    return emit(c, PNX_ABC(PNX_ADDI, b->fill, b->fill, 1)) != NONE;
}

static bool end_rex_block(comp *c, block *b);

// LCOPYR: row `row` of table `from` appended to the list of records `dst`. One of the two may be
// a table a parameter names; the GSEL before the copy chooses it.
static bool copy_row(comp *c, uint32_t row, uint32_t dst, uint32_t from) {
    if (from >= REF_GLOBAL) {
        if (!select_ref(c, from - REF_GLOBAL))
            return false;
        from = PNX_GSELECTED;
    }
    return emit(c, PNX_ABX(PNX_LCOPYR, row, dst)) != NONE && emit(c, from) != NONE;
}

static bool end_do(comp *c, block *b) {
    fn *f = c->f;
    if (!f->dead && !emit_defers(c, b->depth + 1)) // each run of the body leaves it
        return false;
    if (b->use == USE_WITH || b->use == USE_BY)
        return end_rex_block(c, b);
    // An element a filter drops goes on to the next with the stack the pass began with. A block that leaves a value
    // (fold, count, any, all, first, map_into, filter_into) has that value used after it: a dropped element skips
    // that use too, so it lands just before the advance (landing here wrote fold's accumulator from no value).
    const bool after_use = b->use != USE_EACH && b->use != USE_EACH_INDEX && b->use != USE_TIMES;
    if (b->nexts != NONE && (!after_use || f->dead)) { // continue lands here (each), with the stack the pass began with
        if (f->dead) {
            restore(f, &b->in);
            restore_owns(f, b->owns_in, b->locals_mark);
            f->dead = false;
        }
        land(c, &b->nexts);
    }
    if (!f->dead) {
        if (b->use == USE_FOLD) {
            if (f->depth != (uint32_t)b->in.depth + 1 || f->stack[f->depth - 1].type != b->acc_type)
                return type_error(c, "the block of fold leaves the new value of its first parameter");
            if (!write_reg(c, b->acc))
                return false;
        }
        entry verdict = {0};
        uint32_t made = 0;
        if (b->use == USE_MAP) { // the value the block made, out of the way of the stack check
            if (f->depth != (uint32_t)b->in.depth + 1 ||
                f->stack[f->depth - 1].type != gsym(c, b->dst)->type)
                return type_error(c, "the block of map_into leaves one value of the list's type");
            if (!settle(c, f->depth - 1))
                return false;
            made = slot_of(c, f->depth - 1);
            --f->depth;
        }
        const bool tests = b->use == USE_COUNT || b->use == USE_ANY || b->use == USE_ALL || b->use == USE_FIRST ||
                           b->use == USE_FILTER;
        if (tests) {
            if (f->depth != (uint32_t)b->in.depth + 1)
                return type_error(c, "this block leaves one bool: its verdict on the element");
            if (!pop_cond(c, &verdict))
                return false;
        }
        if (!settle_all(c))
            return false;
        if (f->depth == b->out.depth && !same_turn(c, b))
            return false;
        if (!same_stack(f, &b->in))
            return type_error(c, "this block must leave the stack as it found it");
        if (!same_owns(c, b, b->owns_in))
            return false;
        const uint32_t push = (b->use == USE_MAP || b->use == USE_FILTER) &&
                                      gsym(c, b->dst)->strcap
                                  ? PNX_LPUSHS
                                  : PNX_LPUSH;
        if ((b->use == USE_MAP || b->use == USE_FILTER) &&
            gsym(c, b->dst)->kind == GK_ARRAY) {
            uint32_t skip = NONE; // filter_into: past the store when the verdict is false
            if (b->use == USE_FILTER && (!cond_jump(c, &verdict, 1) || !jump_later(c, &skip)))
                return false;
            if (!array_put(c, b, b->use == USE_MAP ? made : b->val))
                return false;
            land(c, &skip);
        } else if (b->use == USE_MAP) { // the instruction after the push runs when the list is full
            if (emit(c, PNX_ABX(push, made, b->dst)) == NONE || !jump_later(c, &b->full))
                return false;
        } else if (b->use == USE_FILTER && gsym(c, b->dst)->record != NONE) {
            // a row that passes is copied: its table rides in the second word; a table a parameter
            // names, on either side, is chosen by a GSEL before the copy (two words more)
            const uint32_t from = row_global(b->element);
            cond_negate(&verdict);
            if (!cond_jump(c, &verdict, from >= REF_GLOBAL || b->dst >= REF_GLOBAL ? 5 : 3) ||
                !copy_row(c, b->val, b->dst, from) || !jump_later(c, &b->full))
                return false;
        } else if (b->use == USE_FILTER) { // pushed when the verdict is true
            cond_negate(&verdict);
            if (!cond_jump(c, &verdict, b->dst >= REF_GLOBAL ? 4 : 2) || emit(c, PNX_ABX(push, b->val, b->dst)) == NONE ||
                !jump_later(c, &b->full))
                return false;
        } else if (b->use == USE_COUNT) { // one more when the verdict is true
            cond_negate(&verdict);
            if (!cond_jump(c, &verdict, 1) || emit(c, PNX_ABC(PNX_ADDI, b->acc, b->acc, 1)) == NONE)
                return false;
        } else if (tests) { // any, first: done at the first true; all: done at the first false
            if (b->use != USE_ALL)
                cond_negate(&verdict);
            if (!cond_jump(c, &verdict, 2) || emit(c, PNX_ABX(PNX_LOADI, b->acc, b->use != USE_ALL)) == NONE ||
                !jump_later(c, &b->exits))
                return false;
        }
        if (after_use && b->nexts != NONE)
            land(c, &b->nexts);
        if (b->use == USE_EACH_INDEX && b->idx != b->cur && emit(c, PNX_ABC(PNX_ADDI, b->idx, b->idx, 1)) == NONE)
            return false;
        c->loop_stride = b->stride == 0xff ? 0 : (uint8_t)(b->stride + 1);
        if (!loop_back(c, b->head, b->cur, b->use == USE_TIMES ? -1 : stem_takes(b->stem) ? 0 : 1))
            return false;
        // A range whose element is a named local the body never stores into: after the first
        // turn the local itself counts (the copy at the top runs once). The rotated loop ends
        // ADDI cur, CHECK, JLT cur lim; those name the local instead and jump past the copy.
        const uint32_t end = f->code.n;
        if (b->elem_local != NONE && !f->locals[b->elem_local].stored && end >= 3 &&
            (*code_at(f, end - 1) & 0xffu) == PNX_JLT && (*code_at(f, end - 3) & 0xffu) == PNX_ADDI &&
            (*code_at(f, b->head + 2) & 0xffu) == PNX_MOVI) {
            const uint32_t reg = f->locals[b->elem_local].reg, back = *code_at(f, end - 1);
            *code_at(f, end - 3) = PNX_ABC(PNX_ADDI, reg, reg, 1);
            *code_at(f, end - 1) = PNX_ABC(PNX_JLT, reg, b->lim, (uint8_t)(int8_t)(OP_SC_OF(back) + 1));
        }
    }
    if (b->fails_rail) { // the take failed: the end of the text is the end of the walk, any other failure is the loop's
        uint32_t join = NONE;
        if (!jump_later(c, &b->exits))
            return false;
        land(c, &b->stubs);
        if (emit(c, PNX_ABX(PNX_GETFAIL, b->ft, 0)) == NONE || emit(c, PNX_ABX(PNX_LOADI, b->ft2, b->end_zero ? 0 : PINAX_ERR_NOT_FOUND)) == NONE ||
            emit(c, PNX_ABC(PNX_JNE, b->ft, b->ft2, 1)) == NONE || !jump_later(c, &b->exits) ||
            emit(c, PNX_ABX(PNX_LOADI, b->fl, 0)) == NONE || !jump_later(c, &join))
            return false;
        land(c, &b->exits);
        if (emit(c, PNX_ABX(PNX_LOADI, b->fl, 1)) == NONE)
            return false;
        land(c, &join);
    } else {
        land(c, &b->exits);
    }
    if (b->full != NONE) { // the list was full: the word fails
        uint32_t over = NONE;
        if (!jump_later(c, &over))
            return false;
        land(c, &b->full);
        if (emit(c, PNX_ABX(PNX_LOADI, b->acc, 0)) == NONE)
            return false;
        land(c, &over);
    }
    close_scope(f, b);
    f->floor = b->floor_mark;
    const block done = *b;
    --f->n_blocks;
    restore(f, &done.in);
    restore_owns(f, done.owns_in, done.locals_mark);
    f->dead = false;
    f->depth -= done.n_hidden;
    if (done.use == USE_FOLD) {
        --f->depth; // the first value; the result takes its place
        if (!push_slot(c, done.acc_type) || !move_slot(c, done.acc_type, slot_of(c, f->depth - 1), done.acc))
            return false;
    }
    if (done.use == USE_COUNT || done.use == USE_ANY || done.use == USE_ALL) {
        const tid type = done.use == USE_COUNT ? TY_INT : TY_BOOL;
        if (!push_slot(c, type) || !move_slot(c, type, slot_of(c, f->depth - 1), done.acc))
            return false;
    }
    if (!advance(c)) // past the end
        return false;
    if (done.use == USE_MAP || done.use == USE_FILTER) { // the list, then the word; fails with full
        if (c->tok.kind != PNX_T_NAME || !name_eq(tok_name(c), done.dst_name) || !advance(c))
            return c->err == PINAX_OK ? syntax(c, "the list to fill is expected right after the end") : false;
        if (gsym(c, done.dst)->kind == GK_ARRAY) { // gives the cells written
            const uint32_t to = top_slot(c, BANK_I, 1);
            if (!settle_all(c) || !move_slot(c, TY_INT, to, done.fill) ||
                emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_FULL)) == NONE ||
                emit(c, PNX_ABC(PNX_JNEI, done.acc, 0, 1)) == NONE)
                return false;
            f->def_at = NONE;
            return guard_op(c, TY_INT);
        }
        if (!settle_all(c) || emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_FULL)) == NONE ||
            emit(c, PNX_ABC(PNX_JNEI, done.acc, 0, 1)) == NONE)
            return false;
        f->def_at = NONE;
        return guard_op(c, TY_NONE);
    }
    if (c->tok.kind != PNX_T_NAME || !name_eq(tok_name(c), done.user))
        return syntax(c, "the procedure that uses the block is expected right after its end");
    if (done.use == USE_FIRST) // the element found, or the failure not_found
        return found_or_fail(c, done.element, done.val, done.acc);
    if (done.fails_rail) { // success skips the jump of the guard; a failure of the walk takes it
        if (emit(c, PNX_ABC(PNX_JNEI, done.fl, 0, 1)) == NONE)
            return false;
        f->def_at = NONE;
        return guard_op(c, TY_NONE);
    }
    return advance(c);
}

// The end of a word that gives a value when `flag` is set and fails with not_found otherwise.
// `value` and `flag` are registers above the stack; the current token is the word.
static bool found_or_fail(comp *c, tid type, uint32_t value, uint32_t flag) {
    const uint32_t dst = top_slot(c, bank_of(type), 1);
    if (!settle_all(c) || !move_slot(c, type, dst, value) ||
        emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_NOT_FOUND)) == NONE || emit(c, PNX_ABC(PNX_JNEI, flag, 0, 1)) == NONE)
        return false;
    c->f->def_at = NONE;
    return guard_op(c, type);
}

// After a stem_begin that took adapters: the register the element is read at (K - cur when reversed), and what loop_back adds
typedef struct adapted { bool any; uint8_t ecur; uint8_t stride; } adapted;
static bool adapted_cursor(comp *c, uint8_t cur, adapted *a) {
    *a = (adapted){c->ad_any, cur, c->ad_any && c->ad_stride != 0xff ? (uint8_t)(c->ad_stride + 1) : 0};
    if (c->ad_any && c->ad_krev != 0xff) {
        if (emit(c, PNX_ABC(PNX_SUB, c->ad_tmp, c->ad_krev, cur)) == NONE)
            return false;
        a->ecur = c->ad_tmp;
    }
    return true;
}

// stem minimum | stem maximum : the smallest or largest int; fails on an empty stem
static bool do_extreme(comp *c, bool largest) {
    fn *f = c->f;
    if (f->depth == f->floor || bank_of(f->stack[f->depth - 1].type) != BANK_NONE)
        return type_error(c, "this procedure takes a rail of int values");
    uint8_t  kind, cur, lim, hidden;
    uint16_t src;
    tid     element_type;
    c->ad_ok = true;
    if (!stem_begin(c, &kind, &cur, &lim, &src, &hidden, &element_type))
        return false;
    const tid walk = c->walk_t;
    adapted ad;
    if ((element_type != TY_INT && element_type != TY_FLOAT && !is_dec(element_type)) || stem_takes(kind))
        return type_error(c, "this procedure takes a rail of int, dec(N) or float values");
    // a float is compared by its order key (D0113): -0.0 below +0.0, and a NaN beats every value, so it is the result
    const bool fl = element_type == TY_FLOAT;
    if (!push_slot(c, element_type) || !push_slot(c, TY_INT) || (fl && (!push_slot(c, TY_INT) || !push_slot(c, TY_INT))))
        return false;
    const uint32_t best = slot_of(c, f->depth - 2 - 2 * fl), flag = slot_of(c, f->depth - 1 - 2 * fl);
    const uint32_t best_key = fl ? slot_of(c, f->depth - 2) : 0, key = fl ? slot_of(c, f->depth - 1) : 0;
    uint32_t       exits = NONE, skipped = NONE;
    abset          ab;
    const bool     blocks = c->ab_n > 0;
    if (blocks) {
        if (!push_slot(c, element_type))
            return false;
        f->stack[f->depth - 1].hidden = true;
    }
    uint32_t element = blocks ? slot_of(c, f->depth - 1) : top_slot(c, BANK_I, 1);
    uint32_t fetch   = element; // a map that changes the type: the rail's element is taken into a local of its own
    tid      ended   = walk;
    if (walk != element_type) {
        const local *l = new_local(c, (name){0}, walk);
        if (!l)
            return false;
        fetch = l->reg;
    }
    if (emit(c, PNX_ABX(PNX_LOADI, flag, 0)) == NONE || emit(c, PNX_ABX(PNX_LOADI, best, 0)) == NONE ||
        (fl && emit(c, PNX_ABX(PNX_LOADI, best_key, 0)) == NONE) || !settle_all(c) || !ab_init(c, &ab))
        return false;
    const uint32_t head = f->code.n;
    if (emit(c, PNX_ABC(PNX_JLT, cur, lim, 1)) == NONE || !jump_later(c, &exits) || !adapted_cursor(c, cur, &ad))
        return false;
    if (kind == STEM_RANGE && !ad.any && !blocks)
        element = cur;
    else if (!stem_element(c, kind, fetch, ad.ecur, src) ||
             (blocks && !ab_run(c, &ab, fetch, &ended, element, element_type, &skipped, &exits)))
        return false;
    // the first element is taken as it is; a later one only when it beats the best so far
    if (fl) { // the keys are compared, and the float and its key kept together
        if (emit(c, PNX_ABC(PNX_FLUN, key, element, 0)) == NONE || emit(c, largest ? PNX_FU_ORDER_HI : PNX_FU_ORDER_LO) == NONE ||
            emit(c, PNX_ABC(PNX_JEQI, flag, 0, 1)) == NONE ||
            emit(c, largest ? PNX_ABC(PNX_JLE, key, best_key, 2) : PNX_ABC(PNX_JLE, best_key, key, 2)) == NONE ||
            emit(c, PNX_ABC(PNX_MOVI, best, element, 0)) == NONE || emit(c, PNX_ABC(PNX_MOVI, best_key, key, 0)) == NONE ||
            emit(c, PNX_ABX(PNX_LOADI, flag, 1)) == NONE)
            return false;
    } else if (emit(c, PNX_ABC(PNX_JEQI, flag, 0, 1)) == NONE ||
               emit(c, largest ? PNX_ABC(PNX_JLE, element, best, 1) : PNX_ABC(PNX_JLE, best, element, 1)) == NONE ||
               emit(c, PNX_ABC(PNX_MOVI, best, element, 0)) == NONE || emit(c, PNX_ABX(PNX_LOADI, flag, 1)) == NONE)
        return false;
    land(c, &skipped);
    c->loop_stride = ad.stride;
    if (!loop_back(c, head, cur, 1))
        return false;
    land(c, &exits);
    f->depth -= (uint32_t)hidden + 2 + 2 * fl + blocks;
    return found_or_fail(c, element_type, best, flag);
}

// sep buf stem join_into : the str values of the stem appended to the buffer, sep between two;
// fails with full when the buffer is (what was appended stays). Like the first value of fold,
// the separator and the buffer come before the stem, which its word takes at once.
static bool do_join(comp *c) {
    fn *f = c->f;
    uint8_t  kind, cur, lim, hidden;
    uint16_t src;
    tid      element;
    if (f->depth == f->floor || f->stack[f->depth - 1].type != TY_STEM)
        return type_error(c, "join_into takes a separator, a buffer and a rail of str: \",\" out s str.words str.join_into");
    if (!stem_begin(c, &kind, &cur, &lim, &src, &hidden, &element))
        return false;
    const uint32_t base = f->depth - hidden; // the operands of the stem begin here
    if (element != TY_STR || base < f->floor + 2 || f->stack[base - 1].type != TY_COLL ||
        gsym(c, f->stack[base - 1].value)->kind != GK_BUFFER ||
        f->stack[base - 2].type != TY_STR)
        return type_error(c, "join_into takes a separator, a buffer and a rail of str: \",\" out s str.words str.join_into");
    const uint32_t gi = (uint32_t)f->stack[base - 1].value;
    // the name of the buffer is no value: out of the stack; the registers of the others stay
    for (uint32_t k = base - 1; k + 1 < f->depth; ++k)
        f->stack[k] = f->stack[k + 1];
    --f->depth;
    if (!settle(c, base - 2))
        return false;
    const uint32_t sep = slot_of(c, base - 2);
    f->stack[base - 2].hidden = true;
    if (!push_slot(c, TY_INT) || !push_slot(c, TY_INT))
        return false;
    const uint32_t first = slot_of(c, f->depth - 2), ok = slot_of(c, f->depth - 1);
    f->stack[f->depth - 2].hidden = f->stack[f->depth - 1].hidden = true;
    const uint32_t piece = top_slot(c, BANK_S, 1);
    uint32_t       exits = NONE, full = NONE;
    if (emit(c, PNX_ABX(PNX_LOADI, first, 1)) == NONE || emit(c, PNX_ABX(PNX_LOADI, ok, 1)) == NONE || !settle_all(c))
        return false;
    const uint32_t head = f->code.n;
    if (stem_takes(kind)) {
        if (!stem_take(c, kind, piece, src, cur, lim) || !jump_later(c, &exits))
            return false;
    } else if (emit(c, PNX_ABC(PNX_JLT, cur, lim, 1)) == NONE || !jump_later(c, &exits) ||
               !stem_element(c, kind, piece, cur, src)) {
        return false;
    }
    if (emit(c, PNX_ABC(PNX_JEQI, first, 1, 2)) == NONE || emit(c, PNX_ABX(PNX_BCAT, sep, gi)) == NONE ||
        !jump_later(c, &full) || emit(c, PNX_ABX(PNX_LOADI, first, 0)) == NONE ||
        emit(c, PNX_ABX(PNX_BCAT, piece, gi)) == NONE || !jump_later(c, &full) ||
        !loop_back(c, head, cur, stem_takes(kind) ? 0 : 1))
        return false;
    land(c, &full);
    if (emit(c, PNX_ABX(PNX_LOADI, ok, 0)) == NONE)
        return false;
    land(c, &exits);
    f->depth -= (uint32_t)hidden + 3;
    if (!settle_all(c) || emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_FULL)) == NONE ||
        emit(c, PNX_ABC(PNX_JNEI, ok, 0, 1)) == NONE)
        return false;
    f->def_at = NONE;
    return guard_op(c, TY_NONE);
}

// s old new buf replace_into : s with every old replaced by new, appended to the buffer; gives
// the number replaced, fails with full when the buffer is (what was appended stays). An empty
// old replaces nothing.
static bool do_replace_into(comp *c) {
    fn *f = c->f;
    const globalsym *g;
    uint32_t         gi;
    if (!need_coll(c, &g, &gi) || !need(c, 3))
        return false;
    for (uint32_t k = 1; k <= 3; ++k) {
        if (f->stack[f->depth - k].type != TY_STR || g->kind != GK_BUFFER)
            return type_error(c, "replace_into takes three str values and a buffer: s old new buf str.replace_into");
        if (!settle(c, f->depth - k))
            return false;
    }
    const uint32_t s = slot_of(c, f->depth - 3), old = slot_of(c, f->depth - 2), with = slot_of(c, f->depth - 1);
    if (!push_slot(c, TY_INT) || !push_slot(c, TY_INT) || !push_slot(c, TY_INT) || !push_slot(c, TY_INT))
        return false;
    const uint32_t count = slot_of(c, f->depth - 4), ok = slot_of(c, f->depth - 3), at = slot_of(c, f->depth - 2),
                   size = slot_of(c, f->depth - 1);
    const uint32_t piece = top_slot(c, BANK_S, 1);
    uint32_t       tail = NONE, full = NONE, over = NONE;
    if (!settle_all(c) || emit(c, PNX_ABX(PNX_LOADI, count, 0)) == NONE || emit(c, PNX_ABX(PNX_LOADI, ok, 1)) == NONE ||
        emit(c, PNX_ABC(PNX_SLEN, size, old, 0)) == NONE || emit(c, PNX_ABC(PNX_JNEI, size, 0, 1)) == NONE ||
        !jump_later(c, &tail))
        return false;
    const uint32_t head = f->code.n;
    if (emit(c, PNX_ABC(PNX_SFIND, at, s, old)) == NONE || !jump_later(c, &tail) ||
        emit(c, PNX_ABC(PNX_STAKE, piece, s, at)) == NONE || emit(c, PNX_ABX(PNX_BCAT, piece, gi)) == NONE ||
        !jump_later(c, &full) || emit(c, PNX_ABX(PNX_BCAT, with, gi)) == NONE || !jump_later(c, &full) ||
        emit(c, PNX_ABC(PNX_ADD, at, at, size)) == NONE || emit(c, PNX_ABC(PNX_SSKIP, s, s, at)) == NONE ||
        emit(c, PNX_ABC(PNX_ADDI, count, count, 1)) == NONE || !loop_back(c, head, count, 0))
        return false;
    land(c, &tail);
    if (emit(c, PNX_ABX(PNX_BCAT, s, gi)) == NONE || !jump_later(c, &full) || !jump_later(c, &over))
        return false;
    land(c, &full);
    if (emit(c, PNX_ABX(PNX_LOADI, ok, 0)) == NONE)
        return false;
    land(c, &over);
    f->depth -= 7;
    const uint32_t to = top_slot(c, BANK_I, 1);
    if (!settle_all(c) || !move_slot(c, TY_INT, to, count) || emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_FULL)) == NONE ||
        emit(c, PNX_ABC(PNX_JNEI, ok, 0, 1)) == NONE)
        return false;
    f->def_at = NONE;
    return guard_op(c, TY_INT);
}

// How field `fd` of a record is packed: a width code of BPUT and SGET, or NONE for str(N) (a
// varint length, then the bytes).
static uint32_t pack_code(const record *r, const field *fd) {
    if (fd->is_str)
        return NONE;
    if (fd->varint)
        return PNX_W_VARINT;
    const uint32_t width = fd->extra;
    return r->big_endian && width != PNX_W_U8 && width != PNX_W_I8 ? width | PNX_W_BE : width;
}

// row buf pack (or fail) : the fields of the row in declaration order, appended to the buffer;
// when it is full the buffer is cut back to what it held. s row unpack (gives rest or fail):
// the fields read into the row, and the bytes after them; nothing is written unless all of
// them read (format otherwise: short, a bool past 1, a str longer than its field). row
// packed_size (gives int): the bytes pack would append.
static bool pack_word(comp *c, name n) {
    fn *f = c->f;
    const bool unpack = name_is(n, "unpack"), size = name_is(n, "packed_size");
    const globalsym *g = NULL;
    uint32_t         gi = 0;
    if (!unpack && !size && !need_coll(c, &g, &gi))
        return false;
    if (!need(c, unpack ? 2 : 1))
        return false;
    const tid row = f->stack[f->depth - 1].type;
    const globalsym *table = is_row(row) ? gsym(c, row_global(row)) : NULL;
    if (!table || table->record == NONE || (g && g->kind != GK_BUFFER) || (unpack && f->stack[f->depth - 2].type != TY_STR))
        return type_error(c, unpack ? "unpack takes a str and a row of a table of records: s row bytes.unpack"
                           : size   ? "packed_size takes a row of a table of records"
                                    : "pack takes a row of a table of records and a buffer: row buf bytes.pack");
    if (f->stack[f->depth - 1].owned)
        return type_error(c, "an owned row is kept in a local before its fields are used");
    const record *r = (const record *)c->records.ptr + table->record;
    const uint32_t tab = row_global(row);
    uint32_t rr, rs = 0;
    if (unpack && !settle(c, f->depth - 2))
        return false;
    if (unpack)
        rs = slot_of(c, f->depth - 2);
    if (!settle(c, f->depth - 1))
        return false;
    rr = slot_of(c, f->depth - 1);
    f->depth -= unpack ? 2 : 1;
    if (!settle_all(c))
        return false;
    // temporaries above the row and the string, which stay where they are
    const uint32_t ib = top_slot(c, BANK_I, 5) + 1, t = ib, ok = ib + 1, aux = ib + 2, acc = ib + 3;
    const uint32_t sb = top_slot(c, BANK_S, 3), v = sb + 1, piece = sb + 2;
    uint32_t       bad = NONE, over = NONE;
    if (size) {
        int64_t fixed = 0;
        for (uint32_t k = 0; k < r->count; ++k) {
            const field *fd = (const field *)c->fields.ptr + r->first + k;
            const uint32_t code = pack_code(r, fd);
            if (code != NONE && code != PNX_W_VARINT)
                fixed += code & PNX_W_BE ? (code & 7u) == PNX_W_64 ? 8 : (code & 7u) == PNX_W_U32 || (code & 7u) == PNX_W_I32 ? 4 : 2
                                         : (code == PNX_W_U8 || code == PNX_W_I8) ? 1 : code == PNX_W_U16 || code == PNX_W_I16 ? 2
                                         : code == PNX_W_U32 || code == PNX_W_I32 ? 4 : 8;
        }
        if (!load_int(c, acc, fixed))
            return false;
        for (uint32_t k = 0; k < r->count; ++k) {
            const field *fd = (const field *)c->fields.ptr + r->first + k;
            const uint32_t code = pack_code(r, fd), where = PNX_FIELD(tab, fd->offset, fd->extra);
            if (code == PNX_W_VARINT) {
                if (emit(c, PNX_ABC(PNX_FGET, t, rr, 0)) == NONE || emit(c, where) == NONE ||
                    emit(c, PNX_ABC(PNX_VLEN, t, t, 0)) == NONE || emit(c, PNX_ABC(PNX_ADD, acc, acc, t)) == NONE)
                    return false;
            } else if (code == NONE) {
                if (emit(c, PNX_ABC(PNX_FGETS, v, rr, 0)) == NONE || emit(c, where) == NONE ||
                    emit(c, PNX_ABC(PNX_SLEN, t, v, 0)) == NONE || emit(c, PNX_ABC(PNX_ADD, acc, acc, t)) == NONE ||
                    emit(c, PNX_ABC(PNX_VLEN, t, t, 0)) == NONE || emit(c, PNX_ABC(PNX_ADD, acc, acc, t)) == NONE)
                    return false;
            }
        }
        if (!push_slot(c, TY_INT))
            return false;
        f->def_at = NONE;
        return emit(c, PNX_ABC(PNX_MOVI, slot_of(c, f->depth - 1), acc, 0)) != NONE && advance(c);
    }
    if (emit(c, PNX_ABX(PNX_LOADI, ok, 1)) == NONE)
        return false;
    if (!unpack) { // the length before, to cut back to
        if (emit(c, PNX_ABX(PNX_BVIEW, v, gi)) == NONE || emit(c, PNX_ABC(PNX_SLEN, aux, v, 0)) == NONE)
            return false;
        for (uint32_t k = 0; k < r->count; ++k) {
            const field *fd = (const field *)c->fields.ptr + r->first + k;
            const uint32_t code = pack_code(r, fd), where = PNX_FIELD(tab, fd->offset, fd->extra);
            if (code == NONE ? emit(c, PNX_ABC(PNX_FGETS, v, rr, 0)) == NONE || emit(c, where) == NONE ||
                                   emit_g(c, PNX_BPUTS, v, 1, gi) == NONE
                             : emit(c, PNX_ABC(PNX_FGET, t, rr, 0)) == NONE || emit(c, where) == NONE ||
                                   emit_g(c, PNX_BPUT, t, code, gi) == NONE)
                return false;
            if (!jump_later(c, &bad))
                return false;
        }
        if (!jump_later(c, &over))
            return false;
        land(c, &bad);
        if (emit(c, PNX_ABX(PNX_BTRUNC, aux, gi)) == NONE || emit(c, PNX_ABX(PNX_LOADI, ok, 0)) == NONE)
            return false;
        land(c, &over);
        f->def_at = NONE;
        return emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_FULL)) != NONE && emit(c, PNX_ABC(PNX_JNEI, ok, 0, 1)) != NONE &&
               guard_op(c, TY_NONE);
    }
    // unpack: first every field is read and checked, then read again and stored
    for (int pass = 0; pass < 2; ++pass) {
        if (emit(c, PNX_ABC(PNX_MOVS, v, rs, 0)) == NONE)
            return false;
        for (uint32_t k = 0; k < r->count; ++k) {
            const field *fd = (const field *)c->fields.ptr + r->first + k;
            const uint32_t code = pack_code(r, fd), where = PNX_FIELD(tab, fd->offset, fd->extra);
            if (code == NONE) {
                if (emit(c, PNX_ABC(PNX_SGETS, piece, v, 1)) == NONE || !jump_later(c, &bad))
                    return false;
                if (pass == 0 && (emit(c, PNX_ABC(PNX_SLEN, t, piece, 0)) == NONE || !load_int(c, aux, fd->extra) ||
                                  emit(c, PNX_ABC(PNX_JLE, t, aux, 1)) == NONE || !jump_later(c, &bad)))
                    return false;
                if (pass == 1 && (emit(c, PNX_ABC(PNX_FSETS, piece, rr, 0)) == NONE || emit(c, where) == NONE))
                    return false;
            } else {
                if (emit(c, PNX_ABC(PNX_SGET, t, v, code)) == NONE || !jump_later(c, &bad))
                    return false;
                if (pass == 0 && fd->type == TY_BOOL &&
                    (emit(c, PNX_ABC(PNX_JLTI, t, 2, 1)) == NONE || !jump_later(c, &bad)))
                    return false;
                if (pass == 1 && (emit(c, PNX_ABC(PNX_FSET, t, rr, 0)) == NONE || emit(c, where) == NONE))
                    return false;
            }
        }
    }
    if (emit(c, PNX_ABC(PNX_MOVS, rs, v, 0)) == NONE || !jump_later(c, &over))
        return false;
    land(c, &bad);
    if (emit(c, PNX_ABX(PNX_LOADI, ok, 0)) == NONE)
        return false;
    land(c, &over);
    f->def_at = NONE;
    return emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_FORMAT)) != NONE && emit(c, PNX_ABC(PNX_JNEI, ok, 0, 1)) != NONE &&
           guard_op(c, TY_STR);
}
