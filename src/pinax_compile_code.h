// pinax_compile_code.h - part of the compiler: code, the compile-time stack, conditions, names.
// Not a header: pinax_compile.c includes it once, in its place, so that it shares that file's
// translation unit and its static names (RFC-0059 Q8, RFC-0063 section 10).

// ---- code ---------------------------------------------------------------------------------

static uint32_t *code_at(fn *f, uint32_t index) {
    return (uint32_t *)f->code.ptr + index;
}

static uint32_t emit_raw(comp *c, uint32_t word) {
    fn *f = c->f;
    uint32_t *slot = vec_push(c, &f->code, sizeof(uint32_t));
    uint32_t *line = slot ? vec_push(c, &f->lines, sizeof(uint32_t)) : NULL;
    if (!line)
        return NONE;
    *slot = word;
    *line = c->inl_line ? c->inl_line : c->tok.line; // an expansion's code is the call's (RFC-0063 D1)
    f->def_at = NONE;
    return f->code.n - 1;
}

static bool select_ref(comp *c, uint32_t reg);

// Before an instruction that changes `global`: a shared global is refused; a collection parameter
// is marked as one the word changes (a shared collection may be given only to a word that reads it).
static bool read_only(comp *c, uint32_t global) {
    if (global < REF_GLOBAL && global < c->globals.n && ((const globalsym *)c->globals.ptr + global)->shared)
        return type_error(c, "a shared global is read-only: nothing here may change it");
    if (global >= REF_GLOBAL && global < PNX_FSELECTED && c->f == c->word_fn) {
        const local *l = ref_local(c, global - REF_GLOBAL);
        if (l)
            ((wordsym *)c->words.ptr + c->def_index)->writes |= (uint16_t)(1u << (l - c->f->locals));
    }
    return true;
}

// One word of code. A global number from REF_GLOBAL up is a collection a reference names: the
// instruction then names PNX_GSELECTED, and a GSEL before it chooses the global (RFC-0018).
static uint32_t emit(comp *c, uint32_t word) {
    fn *f = c->f;
    if (f->second_due) {
        f->second_due = false;
        const uint32_t first = f->code.n - 1, op = f->code.n ? ((uint32_t *)f->code.ptr)[first] & 0xffu : 0;
        if (pnx_writes_global(op) && op != PNX_LCOPYR && op != PNX_SORTBY &&
            !read_only(c, pnx_ops_info[op].second == PNX_X_FIELD ? word & 0xfffu
                          : pnx_ops_info[op].second == PNX_X_GLOBAL ? word : NONE))
            return NONE;
        const bool field_ref = pnx_ops_info[op].second == PNX_X_FIELD && (word & 0xfffu) >= REF_GLOBAL &&
                               (word & 0xfffu) < PNX_FSELECTED;
        const bool global_ref = pnx_ops_info[op].second == PNX_X_GLOBAL && word >= REF_GLOBAL && word < PNX_GSELECTED;
        if (field_ref || global_ref) {
            // a field of a row a reference names, or the global of POOLNX (a pool parameter walked, RFC-0065): the
            // GSEL goes in before the instruction (the second word of an instruction ends what emit_def may retarget,
            // as always); a loop that comes back to the instruction comes back to the GSEL, which was its place
            const uint32_t head = ((uint32_t *)f->code.ptr)[first], line = ((uint32_t *)f->lines.ptr)[first];
            --f->code.n;
            --f->lines.n;
            if (!select_ref(c, (word & 0xfffu) - REF_GLOBAL))
                return NONE;
            const uint32_t at = emit_raw(c, head);
            if (at == NONE)
                return NONE;
            ((uint32_t *)f->lines.ptr)[at] = line;
            return emit_raw(c, global_ref ? PNX_GSELECTED : (word & ~0xfffu) | PNX_FSELECTED);
        }
        return emit_raw(c, word);
    }
    const pnx_opinfo info = pnx_ops_info[word & 0xffu];
    const uint32_t bx = word >> 16;
    if (pnx_writes_global(word & 0xffu) &&
        !read_only(c, info.shape == PNX_F_GLOBAL ? bx : info.c == PNX_K_G ? word >> 24 : NONE))
        return NONE;
    if (info.shape == PNX_F_GLOBAL && bx >= REF_GLOBAL && bx < PNX_GSELECTED) {
        if (!select_ref(c, bx - REF_GLOBAL))
            return NONE;
        word = (word & 0xffffu) | (uint32_t)PNX_GSELECTED << 16;
    }
    f->second_due = info.second != PNX_X_NONE;
    return emit_raw(c, word);
}

// An instruction whose A field is the register it writes and nothing else.
static uint32_t emit_def(comp *c, uint32_t word, int bank) {
    const uint32_t at = emit(c, word);
    if (at != NONE) {
        c->f->def_at = at;
        c->f->def_reg = (uint8_t)(word >> 8);
        c->f->def_bank = (uint8_t)bank;
    }
    return at;
}

// An instruction that names a global in C (AGET, ROW, BPUT, IXGET, TSPAWN, ...). A global
// numbered above 255 does not fit there: the wide form carries it in a second word.
static uint32_t wide_of(uint32_t op) {
    switch (op) {
    case PNX_AGET: return PNX_AGETW;
    case PNX_ASET: return PNX_ASETW;
    case PNX_ROW: return PNX_ROWW;
    case PNX_PALIVE: return PNX_PALIVEW;
    case PNX_IXGET: return PNX_IXGETW;
    case PNX_IXGETS: return PNX_IXGETSW;
    case PNX_IXHAS: return PNX_IXHASW;
    case PNX_IXHASS: return PNX_IXHASSW;
    case PNX_BPUT: return PNX_BPUTW;
    case PNX_BENC: return PNX_BENCW;
    case PNX_JPUTI: return PNX_JPUTIW;
    case PNX_JPUTS: return PNX_JPUTSW;
    case PNX_CPUTS: return PNX_CPUTSW;
    case PNX_CPUTI: return PNX_CPUTIW;
    case PNX_BPUTS: return PNX_BPUTSW;
    case PNX_TSPAWN: return PNX_TSPAWNW;
    case PNX_TRESUME: return PNX_TRESUMEW;
    default: return PNX_TDONEW;
    }
}
static uint32_t emit_g(comp *c, uint32_t op, uint32_t a, uint32_t b, uint32_t global) {
    if (global <= 255)
        return emit(c, PNX_ABC(op, a, b, global));
    if (global >= REF_GLOBAL) { // through a reference: the wide form names the global GSEL chose
        if ((pnx_writes_global(wide_of(op)) && !read_only(c, global)) || !select_ref(c, global - REF_GLOBAL))
            return NONE;
        global = PNX_GSELECTED;
    }
    const uint32_t at = emit(c, PNX_ABC(wide_of(op), a, b, 0));
    return at == NONE || emit(c, global) == NONE ? NONE : at;
}
// The same for an instruction whose result a store may retarget (emit_def); the wide form is
// not retargeted.
static uint32_t emit_g_def(comp *c, uint32_t op, uint32_t a, uint32_t b, uint32_t global, int bank) {
    return global <= 255 ? emit_def(c, PNX_ABC(op, a, b, global), bank) : emit_g(c, op, a, b, global);
}

// A forward jump whose target is not known yet. `chain` links the jumps to the same place.
static bool jump_later(comp *c, uint32_t *chain) {
    const uint32_t at = emit(c, PNX_AX(PNX_JMP, *chain == NONE ? 0xffffffu : *chain));
    if (at == NONE)
        return false;
    if (at >= 0xffffffu)
        return syntax(c, "the procedure is too long");
    *chain = at;
    return true;
}

// The far form of the compare of entry `e` (a compare of the integer banks), or 0 for one that has none.
static uint32_t far_form(uint32_t op) {
    switch (op) {
    case PNX_JEQ: return PNX_JEQF;
    case PNX_JNE: return PNX_JNEF;
    case PNX_JLT: return PNX_JLTF;
    case PNX_JLE: return PNX_JLEF;
    case PNX_JEQI: return PNX_JEQIF;
    case PNX_JNEI: return PNX_JNEIF;
    case PNX_JLTI: return PNX_JLTIF;
    case PNX_JGEI: return PNX_JGEIF;
    default: return 0;
    }
}

// A compare and branch to a place not yet known, in one instruction of two words: the jump is taken when the condition of `e`
// holds, and is added to `chain`, which `land` patches (the distance goes to the second word). Where the compare has no far form
// the caller writes a short jump over a JMP, as before (dispatch fusion, part 1).
static bool cond_jump_far(comp *c, const entry *e, uint32_t *chain) {
    const uint32_t op = far_form(e->op);
    const uint32_t at = emit(c, PNX_ABC(op, e->a, e->b, 0));
    if (at == NONE)
        return false;
    if (at >= 0xffffffu)
        return syntax(c, "the procedure is too long");
    if (emit(c, *chain == NONE ? 0xffffffffu : *chain) == NONE)
        return false;
    *chain = at;
    return true;
}

static void land(comp *c, uint32_t *chain) {
    fn *f = c->f;
    for (uint32_t at = *chain; at != NONE;) {
        if (pnx_ops_info[*code_at(f, at) & 0xffu].second == PNX_X_JUMP) { // a far compare and branch: the link and then the distance live in its second word
            const uint32_t next = *code_at(f, at + 1);
            *code_at(f, at + 1) = (uint32_t)(int32_t)(f->code.n - (at + 2));
            at = next == 0xffffffffu ? NONE : next;
            continue;
        }
        const uint32_t next = *code_at(f, at) >> 8;
        *code_at(f, at) = PNX_AX(PNX_JMP, f->code.n - (at + 1));
        at = next == 0xffffffu ? NONE : next;
    }
    *chain = NONE;
    f->def_at = NONE;
    f->tail_at = NONE; // another path arrives here
}

// String constant `k` and its bytes: the program's, read in place, or this load's.
static pnx_sconst sconst_at(const comp *c, uint32_t k, const uint8_t **bytes) {
    const pinax_state *st = c->st;
    const pnx_sconst   x = k < c->base_sconst ? st->sconst[k] : ((const pnx_sconst *)c->sconst.ptr)[k - c->base_sconst];
    *bytes = x.offset < c->base_strbytes ? st->segment[PNX_SEG_CONST] + x.offset
             : c->strbytes.ptr             ? (const uint8_t *)c->strbytes.ptr + (x.offset - c->base_strbytes)
                                           : (const uint8_t *)""; // an empty one, and this load has no bytes yet
    return x;
}

// One constant per value within a load; a value an earlier load holds too is held again (a few
// bytes), so that a load does not search the whole program.
static uint32_t add_iconst(comp *c, int64_t value) {
    int64_t *all = c->iconst.ptr;
    for (uint32_t k = 0; k < c->iconst.n; ++k) {
        if (all[k] == value)
            return c->base_iconst + k;
    }
    int64_t *slot = vec_push(c, &c->iconst, sizeof(int64_t));
    if (!slot)
        return NONE;
    *slot = value;
    return c->base_iconst + c->iconst.n - 1;
}

static bool load_int(comp *c, uint32_t reg, int64_t value) {
    if (value >= INT16_MIN && value <= INT16_MAX)
        return emit_def(c, PNX_ABX(PNX_LOADI, reg, (uint16_t)(int16_t)value), BANK_I) != NONE;
    const uint32_t k = add_iconst(c, value);
    if (k == NONE)
        return false;
    if (k > 0xffffu)
        return syntax(c, "too many integer constants");
    return emit_def(c, PNX_ABX(PNX_LOADK, reg, k), BANK_I) != NONE;
}

// ---- the compile-time stack ---------------------------------------------------------------

// Virtual register of stack entry `index`: its position among the entries of the same bank.
static uint32_t slot_of(comp *c, uint32_t index) {
    fn *f = c->f;
    const int bank = bank_of(f->stack[index].type);
    uint32_t pos = 0;
    for (uint32_t k = 0; k < index; ++k) {
        if (bank_of(f->stack[k].type) == bank)
            ++pos;
    }
    if (pos + 1 > f->maxslot[bank])
        f->maxslot[bank] = (uint8_t)(pos + 1);
    return SLOT0 + pos;
}

// Virtual register the next pushed value of this bank would get.
static uint32_t top_slot(comp *c, int bank, uint32_t extra) {
    fn *f = c->f;
    uint32_t pos = 0;
    for (uint32_t k = 0; k < f->depth; ++k) {
        if (bank_of(f->stack[k].type) == bank)
            ++pos;
    }
    if (pos + extra > f->maxslot[bank])
        f->maxslot[bank] = (uint8_t)(pos + extra);
    return SLOT0 + pos;
}

// Opens the debug record of a named local: from code word `from` on, its register holds it.
static bool debug_local(comp *c, local *l, uint32_t from) {
    l->drec = NONE;
    if (!l->name.length)
        return true;
    dlocal *d = vec_push(c, &c->f->dlocals, sizeof(dlocal));
    if (!d)
        return false;
    *d = (dlocal){.from = from, .to = NONE, .reg = l->reg, .type = l->type, .name = l->name};
    l->drec = c->f->dlocals.n - 1;
    return true;
}

// A value pushed is new: made after every mark so far. Copies of a value keep its own `born`.
static bool push(comp *c, entry e) {
    fn *f = c->f;
    if (f->depth == MAX_STACK)
        return syntax(c, "the stack is deeper than 64 values here");
    e.born = f->marks;
    f->stack[f->depth++] = e;
    return true;
}

static bool push_slot(comp *c, tid type) {
    if (!push(c, (entry){.type = type, .kind = E_SLOT}))
        return false;
    (void)slot_of(c, c->f->depth - 1); // counts the register
    return true;
}

static bool cond_jump(comp *c, const entry *e, uint32_t skip) {
    return emit(c, PNX_ABC(e->op, e->a, e->b, skip)) != NONE;
}

// Puts the value of a pending condition into `reg` as 0 or 1.
static bool cond_value(comp *c, const entry *e, uint32_t reg) {
    return cond_jump(c, e, 2) && emit(c, PNX_ABX(PNX_LOADI, reg, 0)) != NONE &&
           emit(c, PNX_AX(PNX_JMP, 1)) != NONE && emit(c, PNX_ABX(PNX_LOADI, reg, 1)) != NONE;
}

// Makes entry `index` live in its own register.
static bool settle(comp *c, uint32_t index) {
    entry *e = &c->f->stack[index];
    if (e->kind == E_SLOT || bank_of(e->type) == BANK_NONE)
        return true;
    const uint32_t reg = slot_of(c, index);
    bool ok;
    switch (e->kind) {
    case E_LOCAL:
        ok = emit_def(c, PNX_ABC(bank_of(e->type) == BANK_S ? PNX_MOVS : PNX_MOVI, reg, e->reg, 0), bank_of(e->type)) != NONE;
        break;
    case E_CONST: ok = load_int(c, reg, e->value); break;
    default: ok = cond_value(c, e, reg); break;
    }
    e->kind = E_SLOT;
    return ok;
}

static bool settle_all(comp *c) {
    for (uint32_t k = 0; k < c->f->depth; ++k) {
        if (c->f->stack[k].type == TY_COLL)
            return type_error(c, "the name of an array or list is used at once by a procedure (idx, len, each ...)");
        if (!settle(c, k))
            return false;
    }
    return true;
}

// Register to read entry `index` from. Literals and conditions are put into their register
// first; a local is read where it lives.
static bool reg_of(comp *c, uint32_t index, uint32_t *reg) {
    entry *e = &c->f->stack[index];
    if (e->kind == E_LOCAL) {
        *reg = e->reg;
        return true;
    }
    if (!settle(c, index))
        return false;
    *reg = slot_of(c, index);
    return true;
}

// Whether the floor of the stack is the start of the body of an or_else without to (RFC-0064 I3).
static bool bare_else_floor(const fn *f) {
    for (uint32_t k = f->n_blocks; k-- > 0;) {
        const block *b = f->blocks[k];
        if (b->kind == B_ORELSE && b->bare_else)
            return f->floor == b->in.depth;
    }
    return false;
}

static bool need(comp *c, uint32_t count) {
    const bool sink = c->sink;
    c->sink = false;
    if (c->f->depth - c->f->floor < count && bare_else_floor(c->f))
        return type_error(c, "or_else without to leaves no failure code and takes nothing from below where it began; "
                             "write or_else to e ... end to use the code");
    if (c->f->depth - c->f->floor < count)
        return type_error(c, c->f->bare && c->f->n_blocks == 0
                                 ? "a block without a signature takes nothing; a procedure of the program is given as ref NAME, "
                                   "any other procedure with the block's signature: def str, str gives bool do "
                                   "str.starts_with end"
                                 : "the stack does not hold enough values for this procedure");
    for (uint32_t k = 0; k < count; ++k) {
        const tid type = c->f->stack[c->f->depth - 1 - k].type;
        if (c->f->stack[c->f->depth - 1 - k].owned && !sink)
            return type_error(c, "an owned value is kept in a local or given on at once; this procedure would lose it");
        if (type == TY_STEM)
            return type_error(c, "a rail is not a value: a combining procedure takes it at once");
        if (type == TY_COLL)
            return type_error(c, "the name of an array or list is not a value; a procedure like idx or len takes it");
    }
    return true;
}

// Entry `index` is given to something that takes over an owned value. True when it carried
// one: a fresh owned value, or the value of a local that held one, which is then spent.
static bool give(comp *c, uint32_t index) {
    fn *f = c->f;
    entry *e = &f->stack[index];
    if (e->owned) {
        e->owned = false;
        return true;
    }
    if (e->src && f->locals[e->src - 1].state == L_OWNS) {
        if (f->locals[e->src - 1].deferred && !c->in_defer)
            return type_error(c, "a defer gives this owned value when the block is left; here it can only be lent");
        f->locals[e->src - 1].state = L_MOVED;
        return true;
    }
    return false;
}

// Where a word is left, nothing owned may stay behind.
static bool nothing_owned(comp *c) {
    fn *f = c->f;
    for (uint32_t k = 0; k < f->n_locals; ++k) {
        if (f->locals[k].state == L_OWNS)
            return type_error(c, "an owned value in a local is not given on every path (close, free or store it)");
    }
    for (uint32_t k = 0; k < f->depth; ++k) {
        if (f->stack[k].owned)
            return type_error(c, "an owned value on the stack is not given on every path");
    }
    return true;
}

// The parameter whose register is `reg` and whose type is a reference (RFC-0018).
static const local *ref_local(const comp *c, uint32_t reg) {
    const fn *f = c->f;
    for (uint32_t k = 0; k < f->n_locals; ++k) {
        if (f->locals[k].reg == reg && is_ref(f->locals[k].type))
            return &f->locals[k];
    }
    return NULL;
}

// The table entry of global `gi`; from REF_GLOBAL up, an entry made for the collection a
// reference names: what the type of the reference says of it (the capacity is not known).
static const globalsym *gsym(comp *c, uint32_t gi) {
    if (gi < REF_GLOBAL)
        return (const globalsym *)c->globals.ptr + gi;
    const local *l = ref_local(c, gi - REF_GLOBAL);
    const rtype *r = l ? (const rtype *)c->rtypes.ptr + (l->type - TY_REF) : NULL;
    globalsym *g = &c->refsym[c->refsym_next++ % 4];
    *g = (globalsym){.name = l ? l->name : cname("(reference)"), .kind = r ? r->kind : GK_LIST, .record = NONE,
                     .table = NONE, .key = NONE};
    if (r && r->kind == GK_INDEX) { // over the table an earlier parameter takes, by the field (RFC-0065)
        const local *t = r->strcap < c->f->n_locals ? &c->f->locals[r->strcap] : NULL;
        g->table = t && is_ref(t->type) ? REF_GLOBAL + t->reg : NONE;
        g->key   = ((const record *)c->records.ptr + r->record)->first + r->cell;
        g->type  = TY_NONE;
    } else if (r) {
        g->type = r->record != NONE ? (tid)(TY_REFROW + (gi - REF_GLOBAL)) : r->cell; // rows: a row of this table
        g->strcap = r->strcap;
        g->record = r->record;
    }
    return g;
}

// GSEL for the reference in register `reg`: the kind and element size its type promises are
// checked when it runs.
static bool select_ref(comp *c, uint32_t reg) {
    const local *l = ref_local(c, reg);
    if (!l)
        return type_error(c, "this collection is not reachable here");
    const rtype *r = (const rtype *)c->rtypes.ptr + (l->type - TY_REF);
    uint32_t kind = r->kind == GK_ARRAY ? PNX_G_ARRAY : r->kind == GK_LIST ? PNX_G_LIST
                  : r->kind == GK_QUEUE ? PNX_G_QUEUE : PNX_G_BUFFER;
    uint32_t elem = 0;
    if (r->kind == GK_INDEX) { // the pairing with its table was checked where the word was called (RFC-0065)
        kind = PNX_G_INDEX;
    } else if (r->kind == GK_POOL) {
        kind = PNX_G_POOL;
        elem = ((const record *)c->records.ptr + r->record)->size;
    } else if (r->record != NONE || r->strcap) {
        kind = r->kind == GK_ARRAY ? PNX_G_TABLE : PNX_G_ROWS;
        elem = r->record != NONE ? ((const record *)c->records.ptr + r->record)->size : (uint32_t)r->strcap + 1;
    } else if (r->kind != GK_BUFFER) { // cells: their bytes, and the width code plus one above (RFC-0025)
        elem = is_narrow(r->cell) ? pnx_width_bytes_of(r->cell - TY_NARROW) | (uint32_t)(r->cell - TY_NARROW + 1) << 16
                                  : 8 | (uint32_t)(PNX_W_64 + 1) << 16;
    }
    return emit_raw(c, PNX_ABC(PNX_GSEL, reg, kind, 0)) != NONE && emit_raw(c, elem) != NONE;
}

// The array or list named on top of the stack; pops the name.
static bool need_coll(comp *c, const globalsym **out, uint32_t *index) {
    fn *f = c->f;
    if (f->depth == f->floor || f->stack[f->depth - 1].type != TY_COLL)
        return type_error(c, "this procedure takes the name of an array or list last: i names idx");
    *index = (uint32_t)f->stack[f->depth - 1].value;
    *out = gsym(c, *index);
    --f->depth;
    return true;
}

// ---- conditions ---------------------------------------------------------------------------

static void cond_negate(entry *e) {
    uint8_t t;
    switch (e->op) {
    case PNX_JEQ: e->op = PNX_JNE; break;
    case PNX_JNE: e->op = PNX_JEQ; break;
    case PNX_JLT: e->op = PNX_JLE; t = e->a; e->a = e->b; e->b = t; break; // not a<b  is  b<=a
    case PNX_JLE: e->op = PNX_JLT; t = e->a; e->a = e->b; e->b = t; break;
    case PNX_JEQI: e->op = PNX_JNEI; break;
    case PNX_JNEI: e->op = PNX_JEQI; break;
    case PNX_JLTI: e->op = PNX_JGEI; break;
    case PNX_JSEQ: e->op = PNX_JSNE; break;
    case PNX_JSNE: e->op = PNX_JSEQ; break;
    default: e->op = PNX_JLTI; break;
    }
}

// Pops the top value, which must be a bool, as a condition that is true when the value is.
static bool pop_cond(comp *c, entry *out) {
    fn *f = c->f;
    if (!need(c, 1))
        return false;
    entry *e = &f->stack[f->depth - 1];
    if (e->type != TY_BOOL)
        return type_error(c, "a bool is expected here");
    if (e->kind == E_COND) {
        *out = *e;
    } else {
        uint32_t reg;
        if (!reg_of(c, f->depth - 1, &reg))
            return false;
        *out = (entry){.type = TY_BOOL, .kind = E_COND, .op = PNX_JNEI, .a = (uint8_t)reg, .b = 0};
    }
    --f->depth;
    return true;
}

// ---- names --------------------------------------------------------------------------------

static local *find_local(fn *f, name n) {
    for (uint32_t k = f->n_locals; k-- > 0;) {
        if (!f->locals[k].name.length || !name_eq(f->locals[k].name, n))
            continue;
        if (k >= f->vis)
            return &f->locals[k];
        if (f->cap[k >> 6] >> (k & 63) & 1u) { // named by the list of the block being read (RFC-0063)
            f->used[k >> 6] |= (uint64_t)1 << (k & 63);
            return &f->locals[k];
        }
        // a local of the code around an expansion: not seen inside it
    }
    return NULL;
}

static wordsym *find_word(comp *c, name n, uint32_t *index) {
    const uint32_t k = name_first(c, &c->ix_words, &c->words, sizeof(wordsym), n, c->eval || c->foreign ? 0 : c->base.words,
                                  c->words.n, wordsym_own, 0);
    if (k == NONE)
        return NULL;
    if (index)
        *index = k;
    return (wordsym *)c->words.ptr + k;
}

static fwd *find_fwd(const comp *c, name n, uint32_t *index) {
    const uint32_t k = name_first(c, (nindex *)&c->ix_fwds, &c->fwds, sizeof(fwd), n, 0, c->fwds.n, NULL, 0);
    if (k == NONE)
        return NULL;
    if (index)
        *index = k;
    return (fwd *)c->fwds.ptr + k;
}

// The module a path prefix stands for: `use io` opens io, `use rex as rx` opens rx for rex.
// False when no `use` opened that prefix.
static bool module_of(const comp *c, name prefix, name *real) {
    for (uint32_t k = 0; k < c->n_modules; ++k) {
        if (name_eq(c->modules[k], prefix)) {
            *real = c->module_real[k];
            return true;
        }
    }
    return false;
}

// Whether a `use` opened module `module` under any name.
static bool module_used(const comp *c, name module) {
    for (uint32_t k = 0; k < c->n_modules; ++k) {
        if (name_eq(c->module_real[k], module))
            return true;
    }
    return false;
}

// The number of the loaded source module called `n`, or NONE. The module being compiled is
// not among them: it cannot use itself.
static uint32_t source_module(const comp *c, name n) {
    const name *all = c->srcmods.ptr;
    for (uint32_t k = 0; k < c->srcmods.n; ++k) {
        if (k != c->module && all[k].length && name_eq(all[k], n))
            return k;
    }
    return NONE;
}

// Whether this source opened source module number `m` with `use`.
static bool source_used(const comp *c, uint32_t m) {
    return m != c->module && m < c->srcmods.n && ((const name *)c->srcmods.ptr)[m].length &&
           module_used(c, ((const name *)c->srcmods.ptr)[m]);
}

// The host word `word` of module `module`: its index into state->hosts, or NONE.
static uint32_t find_host(const comp *c, name module, name word) {
    for (uint32_t k = 0; k < c->st->n_hosts; ++k) {
        const pnx_host *h = &c->st->hosts[k];
        if (name_eq(cname(h->name), word) && name_eq(cname(h->module), module))
            return k;
    }
    return NONE;
}

typedef struct core_word {
    const char *name;
    uint8_t     kind, op;
} core_word;

enum { C_STACK, C_ARITH, C_COMPARE, C_BOOL, C_NOT, C_NEG, C_UNARY, C_UCMP, C_CHK, C_CLAMP, C_SELECT };
enum { ST_DUP, ST_DROP, ST_SWAP, ST_OVER, ST_NIP };
enum { CMP_EQ, CMP_NE, CMP_LT, CMP_LE, CMP_GT, CMP_GE };

static const core_word core_words[] = {
    {"dup", C_STACK, ST_DUP},     {"drop", C_STACK, ST_DROP},   {"swap", C_STACK, ST_SWAP},
    {"over", C_STACK, ST_OVER},   {"nip", C_STACK, ST_NIP},
    {"add", C_ARITH, PNX_ADD},    {"sub", C_ARITH, PNX_SUB},    {"mul", C_ARITH, PNX_MUL},
    {"div", C_ARITH, PNX_DIV},    {"mod", C_ARITH, PNX_MOD},    {"neg", C_NEG, PNX_NEG},
    {"wrap_add", C_ARITH, PNX_WADD}, {"wrap_sub", C_ARITH, PNX_WSUB}, {"wrap_mul", C_ARITH, PNX_WMUL},
    {"bit_and", C_ARITH, PNX_AND}, {"bit_or", C_ARITH, PNX_OR}, {"bit_xor", C_ARITH, PNX_XOR},
    {"shl", C_ARITH, PNX_SHL},    {"shr", C_ARITH, PNX_SHR},    {"u_shr", C_ARITH, PNX_USHR},
    {"eq", C_COMPARE, CMP_EQ},    {"ne", C_COMPARE, CMP_NE},    {"lt", C_COMPARE, CMP_LT},
    {"le", C_COMPARE, CMP_LE},    {"gt", C_COMPARE, CMP_GT},    {"ge", C_COMPARE, CMP_GE},
    {"and", C_BOOL, PNX_AND},     {"or", C_BOOL, PNX_OR},       {"not", C_NOT, 0},
    {"sat_add", C_ARITH, PNX_SATADD}, {"sat_sub", C_ARITH, PNX_SATSUB}, {"sat_mul", C_ARITH, PNX_SATMUL},
    {"u_div", C_ARITH, PNX_UDIV}, {"u_mod", C_ARITH, PNX_UMOD}, {"rotl", C_ARITH, PNX_ROTL},
    {"rotr", C_ARITH, PNX_ROTR},  {"mul_hi", C_ARITH, PNX_MULHI}, {"u_mul_hi", C_ARITH, PNX_UMULHI},
    {"floor_div", C_ARITH, PNX_FDIV}, {"floor_mod", C_ARITH, PNX_FMOD},
    {"abs", C_UNARY, PNX_ABS},    {"bit_not", C_UNARY, PNX_BNOT}, {"count_ones", C_UNARY, PNX_POPC},
    {"leading_zeros", C_UNARY, PNX_CLZ}, {"trailing_zeros", C_UNARY, PNX_CTZ}, {"byte_swap", C_UNARY, PNX_BSWAP},
    {"u_lt", C_UCMP, CMP_LT},     {"u_le", C_UCMP, CMP_LE},     {"u_gt", C_UCMP, CMP_GT},
    {"u_ge", C_UCMP, CMP_GE},
    {"chk_add", C_CHK, PNX_CHKADD}, {"chk_sub", C_CHK, PNX_CHKSUB}, {"chk_mul", C_CHK, PNX_CHKMUL},
    {"chk_div", C_CHK, PNX_CHKDIV},
    {"clamp", C_CLAMP, 0},        {"select", C_SELECT, 0},
};

static const core_word *find_core(name n) {
    for (size_t k = 0; k < sizeof core_words / sizeof core_words[0]; ++k) {
        if (name_is(n, core_words[k].name))
            return &core_words[k];
    }
    return NULL;
}

static const constant *find_const(const comp *c, name n) {
    const uint32_t k = name_first(c, (nindex *)&c->ix_consts, &c->consts, sizeof(constant), n,
                                  c->eval || c->foreign ? 0 : c->base.consts, c->consts.n, constant_own, 0);
    return k == NONE ? NULL : (const constant *)c->consts.ptr + k;
}

static uint32_t find_global(const comp *c, name n) {
    return name_first(c, (nindex *)&c->ix_globals, &c->globals, sizeof(globalsym), n, c->eval || c->foreign ? 0 : c->base.globals, c->globals.n,
                      globalsym_own, 0);
}

static uint32_t find_record(const comp *c, name n) {
    return name_first(c, (nindex *)&c->ix_records, &c->records, sizeof(record), n, c->eval || c->foreign ? 0 : c->base.records, c->records.n,
                      record_own, 0);
}

// The extern of this source called `n`: its number in comp.externs, or NONE.
static uint32_t find_extern(const comp *c, name n) {
    return name_first(c, (nindex *)&c->ix_externs, &c->externs, sizeof(externsym), n, c->eval || c->foreign ? 0 : c->base.externs, c->externs.n,
                      externsym_own, 0);
}

// The record a field path begins with: one of this source, or one a module in use exports.
static uint32_t find_record_any(const comp *c, name n) {
    const uint32_t own = find_record(c, n);
    if (own != NONE)
        return own;
    return name_first(c, (nindex *)&c->ix_records, &c->records, sizeof(record), n, 0, c->base.records, record_from,
                      NONE);
}

// Field `n` of record `r`, or NULL.
static const field *find_field(const comp *c, uint32_t r, name n) {
    const record *rec = (const record *)c->records.ptr + r;
    const field *all = (const field *)c->fields.ptr + rec->first;
    for (uint32_t k = 0; k < rec->count; ++k) {
        if (name_eq(all[k].name, n))
            return &all[k];
    }
    return NULL;
}

// Words the compiler expands itself: stems, combining words, the basic string words.
enum {
    BW_RANGE, BW_SUM, BW_EACH, BW_FOLD, BW_TIMES, BW_LEN, BW_IS_EMPTY, BW_BYTE_AT, BW_BYTES,
    BW_IDX, BW_CAPACITY, BW_IS_FULL, BW_CLEAR, BW_PUSH, BW_POP, BW_FIND, BW_TO_INT, BW_TO_STR, BW_ASSERT,
    BW_WORDS, BW_ERR_TEXT, BW_ADD_ROW, BW_IS_NONE, BW_NONE, BW_ROW_INDEX, BW_MAX, BW_MIN,
    BW_APPEND, BW_APPEND_BYTE, BW_APPEND_INT, BW_CONTENTS, BW_TAKE, BW_SKIP, BW_TAKE_LAST, BW_SKIP_LAST,
    BW_STARTS_WITH, BW_ENDS_WITH, BW_CONTAINS, BW_LOOKUP, BW_INSERT, BW_REMOVE, BW_HAS, BW_REPLACE, BW_PUT, BW_PEEK,
    BW_ALLOC, BW_FREE, BW_IS_ALIVE, BW_COUNT, BW_ANY, BW_ALL, BW_FIRST, BW_EACH_INDEX, BW_MAP_INTO, BW_FILTER_INTO, BW_MINIMUM, BW_MAXIMUM,
    BW_SPAWN, BW_YIELD, BW_RESUME, BW_IS_DONE, BW_CANCEL, BW_RUN_ALL, BW_TASK_TAG,
    BW_SLICE, BW_CUT, BW_TRY_CUT, BW_TRIM, BW_TRIM_LEFT, BW_TRIM_RIGHT, BW_LINES, BW_SPLIT, BW_FIND_LAST, BW_COMPARE,
    BW_FIXED, BW_HEX, BW_BIN, BW_HEX_PAD, BW_ZERO_PAD, BW_PAD_LEFT, BW_PAD_RIGHT, BW_CALL, BW_MARK, BW_RELEASE, BW_REGION_FREE,
    BW_SPAN, BW_CHARS, BW_JOIN_INTO, BW_UPPER, BW_LOWER, BW_REPEAT, BW_TO_INT_BASE, BW_IS_UTF8, BW_CHAR_COUNT,
    BW_REPLACE_INTO, BW_APPEND_HEX, BW_CRC32, BW_FNV1A, BW_HASH64, BW_BASE64_ENCODE, BW_BASE64_DECODE,
    BW_HEX_ENCODE, BW_HEX_DECODE, BW_URL_ENCODE, BW_URL_DECODE, BW_TRUNCATE, BW_PTN_IS_MATCH, BW_PTN_MATCH,
    BW_PTN_CAPTURE, BW_PTN_MATCHES, BW_PTN_REPLACE, BW_RX, BW_RX_COMPILE, BW_RX_IS_MATCH, BW_RX_MATCH, BW_RX_CUT,
    BW_RX_MATCHES, BW_RX_SPLIT, BW_RX_REPLACE, BW_RX_REPLACE_INTO, BW_WAIT_TAKE, BW_WAIT_PUT, BW_RESCALE, BW_TO_DEC,
    BW_SORT, BW_SORT_DESC, BW_SORT_BY, BW_SORT_BY_DESC,
    BW_F_ADD, BW_F_SUB, BW_F_MUL, BW_F_DIV, BW_F_NEG, BW_F_ABS, BW_NEAR, BW_IS_NAN, BW_IS_FINITE, BW_TO_FLOAT,
    BW_F_TO_INT, BW_STR_TO_FLOAT, BW_F_SQRT, BW_F_FLOOR, BW_F_CEIL, BW_F_TRUNC, BW_F_ROUND, BW_F_MIN, BW_F_MAX,
    BW_ARR_INSERT, BW_ARR_REMOVE, BW_ARR_REVERSE, BW_ARR_COPY, BW_ARR_SEARCH
};
static const struct builtin {
    const char *name;
    uint8_t     id;
    uint8_t     module; // 0: core, written bare; 1: module str; 2: module fmt - written str.word, fmt.word
} builtins[] = {
    {"range", BW_RANGE, 0},     {"sum", BW_SUM, 0},        {"each", BW_EACH, 0},
    {"fold", BW_FOLD, 0},       {"times", BW_TIMES, 0},    {"len", BW_LEN, 0},
    {"is_empty", BW_IS_EMPTY, 0}, {"byte_at", BW_BYTE_AT, 1}, {"bytes", BW_BYTES, 1},
    {"idx", BW_IDX, 0},         {"capacity", BW_CAPACITY, 0}, {"is_full", BW_IS_FULL, 0},
    {"clear", BW_CLEAR, 0},     {"push", BW_PUSH, 0},      {"pop", BW_POP, 0},
    {"find", BW_FIND, 1},        {"to_int", BW_TO_INT, 1},   {"to_str", BW_TO_STR, 1},
    {"assert", BW_ASSERT, 0},   {"words", BW_WORDS, 1},     {"err_text", BW_ERR_TEXT, 0},
    {"add_row", BW_ADD_ROW, 0}, {"is_none", BW_IS_NONE, 0}, {"none", BW_NONE, 0},
    {"row_index", BW_ROW_INDEX, 0}, {"max", BW_MAX, 0},    {"min", BW_MIN, 0},
    {"append", BW_APPEND, 0},   {"append_byte", BW_APPEND_BYTE, 0}, {"append_int", BW_APPEND_INT, 0},
    {"contents", BW_CONTENTS, 0}, {"take", BW_TAKE, 0},    {"skip", BW_SKIP, 1},
    {"take_last", BW_TAKE_LAST, 1}, {"skip_last", BW_SKIP_LAST, 1},
    {"starts_with", BW_STARTS_WITH, 1}, {"ends_with", BW_ENDS_WITH, 1}, {"contains", BW_CONTAINS, 1},
    {"lookup", BW_LOOKUP, 0},   {"insert", BW_INSERT, 0},  {"remove", BW_REMOVE, 0}, {"has", BW_HAS, 0},
    {"replace", BW_REPLACE, 1},  {"put", BW_PUT, 0},        {"peek", BW_PEEK, 0},
    {"alloc", BW_ALLOC, 0},     {"free", BW_FREE, 0},      {"is_alive", BW_IS_ALIVE, 0},
    {"count", BW_COUNT, 0},     {"any", BW_ANY, 0},        {"all", BW_ALL, 0},
    {"first", BW_FIRST, 0},     {"each_index", BW_EACH_INDEX, 0},
    {"map_into", BW_MAP_INTO, 0}, {"filter_into", BW_FILTER_INTO, 0},
    {"spawn", BW_SPAWN, 0},     {"yield", BW_YIELD, 0},    {"resume", BW_RESUME, 0},
    {"is_done", BW_IS_DONE, 0}, {"cancel", BW_CANCEL, 0},  {"run_all", BW_RUN_ALL, 0},
    {"task_tag", BW_TASK_TAG, 0},
    {"wait_take", BW_WAIT_TAKE, 0}, {"wait_put", BW_WAIT_PUT, 0},
    {"rescale", BW_RESCALE, 0}, {"to_dec", BW_TO_DEC, 1},
    {"minimum", BW_MINIMUM, 0}, {"maximum", BW_MAXIMUM, 0},
    {"slice", BW_SLICE, 1},         {"cut", BW_CUT, 1},            {"try_cut", BW_TRY_CUT, 1},
    {"trim", BW_TRIM, 1},           {"trim_left", BW_TRIM_LEFT, 1}, {"trim_right", BW_TRIM_RIGHT, 1},
    {"lines", BW_LINES, 1},         {"split", BW_SPLIT, 1},        {"find_last", BW_FIND_LAST, 1},
    {"compare", BW_COMPARE, 1},     {"pad_left", BW_PAD_LEFT, 1},  {"pad_right", BW_PAD_RIGHT, 1},
    {"hex", BW_HEX, 2},             {"bin", BW_BIN, 2},            {"hex_pad", BW_HEX_PAD, 2},
    {"zero_pad", BW_ZERO_PAD, 2},   {"fixed", BW_FIXED, 2},   {"call", BW_CALL, 0},          {"mark", BW_MARK, 0},
    {"release", BW_RELEASE, 0},     {"region_free", BW_REGION_FREE, 0},
    {"span", BW_SPAN, 1},           {"chars", BW_CHARS, 1},        {"join_into", BW_JOIN_INTO, 1},
    {"upper", BW_UPPER, 1},         {"lower", BW_LOWER, 1},        {"repeat", BW_REPEAT, 1},
    {"to_int_base", BW_TO_INT_BASE, 1}, {"is_utf8", BW_IS_UTF8, 1}, {"char_count", BW_CHAR_COUNT, 1},
    {"replace_into", BW_REPLACE_INTO, 1}, {"append_hex", BW_APPEND_HEX, 2},
    {"crc32", BW_CRC32, 3},         {"fnv1a", BW_FNV1A, 3},        {"hash64", BW_HASH64, 3},
    {"base64_encode", BW_BASE64_ENCODE, 4}, {"base64_decode", BW_BASE64_DECODE, 4},
    {"hex_encode", BW_HEX_ENCODE, 4}, {"hex_decode", BW_HEX_DECODE, 4},
    {"url_encode", BW_URL_ENCODE, 4}, {"url_decode", BW_URL_DECODE, 4},
    {"truncate", BW_TRUNCATE, 0},
    {"sort", BW_SORT, 0},           {"sort_desc", BW_SORT_DESC, 0},
    {"sort_by", BW_SORT_BY, 0},     {"sort_by_desc", BW_SORT_BY_DESC, 0},
    {"is_match", BW_PTN_IS_MATCH, 6}, {"match", BW_PTN_MATCH, 6},   {"capture", BW_PTN_CAPTURE, 6},
    {"matches", BW_PTN_MATCHES, 6}, {"replace", BW_PTN_REPLACE, 6},
    {"rx", BW_RX, 7},               {"compile", BW_RX_COMPILE, 7}, {"is_match", BW_RX_IS_MATCH, 7},
    {"match", BW_RX_MATCH, 7},      {"cut_match", BW_RX_CUT, 7},   {"matches", BW_RX_MATCHES, 7},
    {"split", BW_RX_SPLIT, 7},      {"replace", BW_RX_REPLACE, 7}, {"replace_into", BW_RX_REPLACE_INTO, 7},
    {"len", BW_LEN, 1},             {"is_empty", BW_IS_EMPTY, 1},  {"take", BW_TAKE, 1},
    {"add", BW_F_ADD, 13},          {"sub", BW_F_SUB, 13},         {"mul", BW_F_MUL, 13},
    {"div", BW_F_DIV, 13},          {"neg", BW_F_NEG, 13},         {"abs", BW_F_ABS, 13},
    {"near", BW_NEAR, 13},          {"is_nan", BW_IS_NAN, 13},     {"is_finite", BW_IS_FINITE, 13},
    {"from_int", BW_TO_FLOAT, 13},  {"to_int", BW_F_TO_INT, 13},   {"to_float", BW_STR_TO_FLOAT, 1},
    {"sqrt", BW_F_SQRT, 13},        {"floor", BW_F_FLOOR, 13},     {"ceil", BW_F_CEIL, 13},
    {"trunc", BW_F_TRUNC, 13},      {"round", BW_F_ROUND, 13},     {"min", BW_F_MIN, 13},
    {"max", BW_F_MAX, 13},
    {"insert_at", BW_ARR_INSERT, 14}, {"remove_at", BW_ARR_REMOVE, 14}, {"reverse", BW_ARR_REVERSE, 14},
    {"copy", BW_ARR_COPY, 14},       {"search", BW_ARR_SEARCH, 14},
};

// A word of the core (module 0, written bare) or of a standard module (1: str, 2: fmt, written
// with the module: str.len). `len`, `is_empty` and `take` exist twice: bare for collections
// and queues, in `str` for strings.
// The standard modules, part of the language: their number in the builtin table, or 0.
static uint8_t standard_module(name n) {
    return name_is(n, "str") ? 1 : name_is(n, "fmt") ? 2 : name_is(n, "hash") ? 3 : name_is(n, "encode") ? 4
         : name_is(n, "bytes") ? 5 : name_is(n, "ptn") ? 6 : name_is(n, "rex") ? 7 : name_is(n, "json") ? 8
         : name_is(n, "csv") ? 9 : name_is(n, "sheet") ? 10
         : name_is(n, "toml") ? 11 : name_is(n, "md") ? 12 : name_is(n, "f") ? 13 : name_is(n, "arr") ? 14 : 0;
}

static const struct builtin *find_builtin(name n, uint8_t module) {
    for (size_t k = 0; k < sizeof builtins / sizeof builtins[0]; ++k) {
        if (builtins[k].module == module && name_is(n, builtins[k].name))
            return &builtins[k];
    }
    return NULL;
}

// A name every part of the source sees: a word, a constant, a global, a type, a core word.
static bool name_is_global(comp *c, name n) {
    return find_word(c, n, NULL) || find_fwd(c, n, NULL) || find_extern(c, n) != NONE || find_core(n) || type_of_name(c, n) != TY_NONE ||
           name_is(n, "float") || name_is(n, "raw") || name_is(n, "dec") || low_name(n, &(uint32_t){0}) ||
           find_record(c, n) != NONE ||
           name_is(n, "err") || find_const(c, n) || find_global(c, n) != NONE || find_builtin(n, 0);
}

// No shadowing (RFC-0008 section 3.3): a new local or loop name must not be a visible name.
static bool outside_local(comp *c, name n);
static bool outside_error(comp *c);

static bool name_is_free(comp *c, name n) {
    if (language_name(n))
        return language_taken(c, PINAX_ERR_TYPE, n);
    if (find_local(c->f, n) || name_is_global(c, n))
        return type_error(c, "this name is already visible here; a new name may not hide it");
    if (outside_local(c, n)) // RFC-0063: a block names the caller's locals it uses
        return outside_error(c);
    for (uint32_t k = 0; k < c->f->n_blocks; ++k) {
        if (c->f->blocks[k]->name.length && name_eq(c->f->blocks[k]->name, n))
            return type_error(c, "this name is already visible here; a new name may not hide it");
    }
    return true;
}

// A word of the language: a core word, a word the compiler expands, a type of the language.
static bool language_name(name n) {
    return find_core(n) || find_builtin(n, 0) || basic_type(n) != TY_NONE || name_is(n, "float") || name_is(n, "raw") ||
           name_is(n, "dec") || low_name(n, &(uint32_t){0});
}

// A procedure of the core, written bare: a module may export a procedure of this name, written MODULE.NAME (RFC-0064 I1).
static bool core_proc(name n) { return find_core(n) || find_builtin(n, 0); }

// A new name that the language has taken (RFC-0030 Q4): one message wherever the name is made.
static bool language_taken(comp *c, pinax_err err, name n) {
    static const char said[] = " is a procedure of the language; choose another name";
    uint32_t at = 0;
    for (uint32_t i = 0; i < n.length && at + sizeof said < sizeof c->note; ++i)
        c->note[at++] = (char)n.text[i];
    __builtin_memcpy(c->note + at, said, sizeof said);
    return error(c, err, c->note);
}

// A new name that is visible already: the language's, or one of the program's.
static bool defined_twice(comp *c, name n) {
    return language_name(n) ? language_taken(c, PINAX_ERR_TYPE, n) : type_error(c, "this name is already defined");
}

// Where a new name is due and the token is none: a reserved word gets the message of a taken name.
static bool name_due(comp *c, const char *message) {
    return c->tok.kind == PNX_T_RESERVED ? language_taken(c, PINAX_ERR_SYNTAX, tok_name(c)) : syntax(c, message);
}
