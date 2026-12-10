// pinax_compile_words.h - part of the compiler: words of the core, calls, storing, control, case, cat.
// Not a header: pinax_compile.c includes it once, in its place, so that it shares that file's
// translation unit and its static names (RFC-0059 Q8, RFC-0063 section 10).

// ---- words of the core --------------------------------------------------------------------

static bool move_slot(comp *c, tid type, uint32_t to, uint32_t from) {
    return emit_def(c, PNX_ABC(bank_of(type) == BANK_S ? PNX_MOVS : PNX_MOVI, to, from, 0), bank_of(type)) != NONE;
}

static bool stack_word(comp *c, int which) {
    fn *f = c->f;
    if (!need(c, which == ST_DUP || which == ST_DROP ? 1 : 2))
        return false;
    entry *top = &f->stack[f->depth - 1];
    switch (which) {
    case ST_DROP:
        --f->depth;
        return true;
    case ST_DUP:
    case ST_OVER: {
        const uint32_t from = f->depth - (which == ST_DUP ? 1u : 2u);
        entry copy = f->stack[from];
        if (copy.kind == E_SLOT) {
            const uint32_t source = slot_of(c, from);
            if (!push_slot(c, copy.type))
                return false;
            f->stack[f->depth - 1].born = copy.born;
            return move_slot(c, copy.type, slot_of(c, f->depth - 1), source);
        }
        if (!push(c, copy))
            return false;
        f->stack[f->depth - 1].born = copy.born;
        return true;
    }
    case ST_NIP: {
        entry *under = top - 1;
        if (top->kind == E_SLOT && bank_of(top->type) == bank_of(under->type)) {
            const uint32_t from = slot_of(c, f->depth - 1), to = slot_of(c, f->depth - 2);
            if (!move_slot(c, top->type, to, from))
                return false;
        }
        *under = *top;
        --f->depth;
        return true;
    }
    default: { // ST_SWAP
        entry *under = top - 1;
        if (bank_of(top->type) == bank_of(under->type) && (top->kind == E_SLOT || under->kind == E_SLOT)) {
            // Both through registers: the upper value goes one above, the lower moves up, the
            // upper comes down. Entries that are not in a register yet are put there first.
            if (!settle(c, f->depth - 2) || !settle(c, f->depth - 1))
                return false;
            const uint32_t lo = slot_of(c, f->depth - 2), hi = slot_of(c, f->depth - 1);
            const uint32_t spare = top_slot(c, bank_of(top->type), 1);
            const tid      t = top->type, u = under->type;
            if (!move_slot(c, t, spare, hi) || !move_slot(c, u, hi, lo) || !move_slot(c, t, lo, spare))
                return false;
        }
        const entry e = *top;
        *top = *under;
        *under = e;
        return true;
    }
    }
}

#define OP_SC_OF(w) ((int32_t)(int8_t)((w) >> 24))

static bool fits8(int64_t v) {
    return v >= INT8_MIN && v <= INT8_MAX;
}

// Arithmetic on two values of one narrow type (RFC-0025): the result is of the type, or the
// fault overflow; wrap_* wraps at the width, sat_* stops at its ends. The bit words that are
// closed over the type are the plain instructions; the rest go through NARITH with the width.
static bool narrow_arith(comp *c, uint32_t op, const entry *a, const entry *b, uint32_t width) {
    fn *f = c->f;
    if (a->type != b->type || width == NONE)
        return type_error(c, "this procedure takes two values of one type: u8 with u8, int with int; u8 and raw convert");
    const bool u64 = width == PNX_W_64, is_signed = width >= PNX_W_I8;
    uint32_t   narrow = NONE, plain = NONE;
    switch (op) {
    case PNX_ADD: narrow = PNX_NA_ADD; break;
    case PNX_SUB: narrow = PNX_NA_SUB; break;
    case PNX_MUL: narrow = PNX_NA_MUL; break;
    case PNX_DIV: narrow = PNX_NA_DIV; break;
    case PNX_MOD: narrow = PNX_NA_MOD; break;
    case PNX_WADD: narrow = PNX_NA_WADD; break;
    case PNX_WSUB: narrow = PNX_NA_WSUB; break;
    case PNX_WMUL: narrow = PNX_NA_WMUL; break;
    case PNX_SATADD: narrow = PNX_NA_SATADD; break;
    case PNX_SATSUB: narrow = PNX_NA_SATSUB; break;
    case PNX_SATMUL: narrow = PNX_NA_SATMUL; break;
    case PNX_SHL: if (u64) plain = PNX_SHL; else narrow = PNX_NA_SHL; break; // the bits shifted out leave
    case PNX_AND: case PNX_OR: case PNX_XOR: plain = op; break;
    case PNX_SHR: plain = u64 ? PNX_USHR : PNX_SHR; break; // a signed value keeps its sign, an unsigned one fills with 0
    case PNX_USHR:
        if (is_signed)
            return type_error(c, "u_shr takes an int or an unsigned type; a signed type shifts with shr");
        plain = u64 ? PNX_USHR : PNX_SHR;
        break;
    case PNX_UDIV: case PNX_UMOD: case PNX_FDIV: case PNX_FMOD:
        if (is_signed)
            return type_error(c, "u_div, u_mod, floor_div and floor_mod take an int or an unsigned type");
        if (u64)
            plain = op == PNX_UDIV || op == PNX_FDIV ? PNX_UDIV : PNX_UMOD;
        else
            narrow = op == PNX_UDIV || op == PNX_FDIV ? PNX_NA_DIV : PNX_NA_MOD;
        break;
    case PNX_MULHI: case PNX_UMULHI:
        if (!u64)
            return type_error(c, "mul_hi and u_mul_hi take an int or a u64; for a narrow type take raw");
        plain = PNX_UMULHI;
        break;
    case PNX_ROTL: case PNX_ROTR:
        if (!u64)
            return type_error(c, "rotl and rotr take an int or a u64; for a narrow type take raw");
        plain = op;
        break;
    default: return type_error(c, "this procedure takes int values; for a narrow type take raw");
    }
    const uint32_t dst = slot_of(c, f->depth - 2);
    uint32_t       ra, rb;
    if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb))
        return false;
    if (plain != NONE) {
        if (emit_def(c, PNX_ABC(plain, dst, ra, rb), BANK_I) == NONE)
            return false;
    } else if (emit_def(c, PNX_ABC(PNX_NARITH, dst, ra, rb), BANK_I) == NONE || emit(c, PNX_NX(narrow, width)) == NONE) {
        return false;
    }
    const tid result = a->type;
    f->depth -= 2;
    return push_slot(c, result);
}

// n u8 (a fault outside the type; a constant is refused), n low_u8 (the low bits)
static bool narrow_convert(comp *c, uint32_t width, bool low) {
    fn *f = c->f;
    if (!need(c, 1))
        return false;
    entry *e = &f->stack[f->depth - 1];
    const tid      to = (tid)(TY_NARROW + width);
    const uint32_t from = narrow_width(c, e->type);
    if (e->type != TY_INT && (from == NONE || base_of(c, e->type) != e->type))
        return type_error(c, "u8, u16, u32, u64, i8, i16, i32 and low_u8 ... are made from an int or from one "
                             "another; for a declared type take raw first");
    if (e->type == to)
        return advance(c);
    if (e->kind == E_CONST) {
        if (low)
            e->value = wrap_width(e->value, width);
        else if (!const_fits(e->value, from, width))
            return type_error(c, "the constant is outside the range of this type; low_u8 and the others keep the low bits");
        e->type = to;
        return advance(c);
    }
    uint32_t ra;
    if (low) {
        const uint32_t dst = slot_of(c, f->depth - 1);
        if (!reg_of(c, f->depth - 1, &ra) || emit_def(c, PNX_ABC(PNX_NUN, dst, ra, 0), BANK_I) == NONE ||
            emit(c, PNX_NX(PNX_NU_LOW, width)) == NONE)
            return false;
        e->kind = E_SLOT;
        e->src = 0;
    } else if (!always_fits(from, width)) { // the check, where the value may lie outside the type
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        if (emit(c, PNX_ABC(PNX_NUN, ra, ra, 0)) == NONE ||
            emit(c, PNX_NX(from == PNX_W_64 ? PNX_NU_FITU : PNX_NU_FIT, width)) == NONE)
            return false;
        f->def_at = NONE;
    }
    e->type = to;
    return advance(c);
}

// The bits of the value at stack index `idx` as the hex, binary and byte words see them: a
// narrow value below 64 bits is masked to its width into a scratch register (RFC-0025); an int
// or a u64 is its register.
// An int literal given where a cell, field or case subject of a narrow type is: it takes the type
// when it lies in the range, else the source is refused (RFC-0025).
static bool item_narrow(comp *c, tid *type, int64_t value, tid target) {
    if (*type != TY_INT || !is_narrow(target))
        return true;
    if (!const_fits(value, NONE, target - TY_NARROW))
        return type_error(c, "the constant is outside the range of the type of the cell or field");
    *type = target;
    return true;
}

static bool pattern_of(comp *c, uint32_t idx, uint32_t *reg) {
    const uint32_t width = narrow_width(c, c->f->stack[idx].type);
    uint32_t ra;
    if (!reg_of(c, idx, &ra))
        return false;
    if (width == NONE || width == PNX_W_64) {
        *reg = ra;
        return true;
    }
    const uint32_t temp = top_slot(c, BANK_I, 1);
    if (emit(c, PNX_ABC(PNX_NUN, temp, ra, 0)) == NONE || emit(c, PNX_NX(PNX_NU_LOW, unsigned_width(width))) == NONE)
        return false;
    c->f->def_at = NONE;
    *reg = temp;
    return true;
}
// Whether a value is printed as a decimal number: int, dec(N) and the narrow types (a u64 unsigned).
static bool is_number(const comp *c, tid type) {
    return type == TY_INT || type == TY_FLOAT || is_dec(type) || narrow_width(c, type) != NONE;
}
static uint32_t decimal_op(const comp *c, tid type, uint32_t ra, uint32_t scratch) {
    if (type == TY_FLOAT)
        return PNX_ABC(PNX_RCATD, scratch, ra, PNX_DEC_FLOAT);
    if (is_dec(type))
        return PNX_ABC(PNX_RCATD, scratch, ra, type - TY_DEC);
    return narrow_width(c, type) == PNX_W_64 ? PNX_ABC(PNX_RCATU, scratch, ra, 0) : PNX_ABC(PNX_RCATI, scratch, ra, 0);
}

static bool arith_word(comp *c, uint32_t op) {
    fn *f = c->f;
    if (!need(c, 2))
        return false;
    entry *a = &f->stack[f->depth - 2], *b = &f->stack[f->depth - 1];
    if (a->type == TY_FLOAT || b->type == TY_FLOAT) // RFC-0056: the float words are their own (D0111)
        return type_error(c, "the int procedures take no float; a float is computed with f.add, f.sub, f.mul and f.div");
    if (narrow_width(c, a->type) != NONE || narrow_width(c, b->type) != NONE) // RFC-0025
        return narrow_arith(c, op, a, b, narrow_width(c, a->type));
    if (op == PNX_MUL && is_dec(a->type) && is_dec(b->type)) { // dec(A) dec(B) mul : dec(A+B), exact (RFC-0019)
        const uint32_t scale = (a->type - TY_DEC) + (b->type - TY_DEC);
        if (scale > 18)
            return type_error(c, "dec(A) times dec(B) is dec(A+B), and A+B is at most 18; rescale one first");
        uint32_t ra, rb;
        const uint32_t dst = slot_of(c, f->depth - 2);
        if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb) || emit_def(c, PNX_ABC(PNX_MUL, dst, ra, rb), BANK_I) == NONE)
            return false;
        f->depth -= 2;
        return push_slot(c, (tid)(TY_DEC + scale));
    }
    // A declared type D over int (RFC-0017 section 3.1): D and D are added and subtracted; D is
    // multiplied by a plain int from either side, divided by one and taken modulo one.
    const bool da = a->type != TY_INT && num_base(c, a->type) == TY_INT;
    const bool db = b->type != TY_INT && num_base(c, b->type) == TY_INT;
    const bool scaled = (op == PNX_MUL && ((da && b->type == TY_INT) || (db && a->type == TY_INT))) ||
                        ((op == PNX_DIV || op == PNX_MOD) && da && b->type == TY_INT);
    const tid result = db && !da ? b->type : a->type;
    if (!scaled && is_dec(a->type) && is_dec(b->type) && a->type != b->type && (op == PNX_ADD || op == PNX_SUB))
        return type_error(c, "two dec values of different scales: rescale one first (d 2 rescale)");
    if (!scaled && (is_dec(a->type) || is_dec(b->type)) && (op == PNX_DIV || op == PNX_MOD))
        return type_error(c, "a dec is divided by an int, not by a dec; for a share, rescale first and divide by the int");
    if (!scaled && (a->type != b->type || num_base(c, a->type) != TY_INT ||
                    (a->type != TY_INT && op != PNX_ADD && op != PNX_SUB)))
        return type_error(c, (da || db) && (a->type == b->type || a->type == TY_INT || b->type == TY_INT)
                                 ? "a declared type is added to and subtracted from its own type, and multiplied, divided "
                                   "or taken modulo by an int; for other arithmetic take raw"
                                 : "this procedure takes two int values, or two of the same declared type");
    const uint32_t dst = slot_of(c, f->depth - 2);
    uint32_t ra, rb;
    // a small constant on top goes into the instruction (C, a signed byte)
    const uint32_t with_imm = op == PNX_MUL ? PNX_MULI : op == PNX_DIV ? PNX_DIVI : op == PNX_MOD ? PNX_MODI
                            : op == PNX_AND ? PNX_ANDI : op == PNX_OR  ? PNX_ORI  : op == PNX_XOR ? PNX_XORI
                            : op == PNX_SHL ? PNX_SHLI : op == PNX_SHR ? PNX_SHRI : op == PNX_USHR ? PNX_USHRI
                            : op == PNX_WMUL ? PNX_WMULI : NONE;
    if ((op == PNX_ADD || op == PNX_SUB) && b->kind == E_CONST && fits8(op == PNX_ADD ? b->value : -b->value)) {
        const int64_t imm = op == PNX_ADD ? b->value : -b->value;
        if (!reg_of(c, f->depth - 2, &ra) || emit_def(c, PNX_ABC(PNX_ADDI, dst, ra, (uint8_t)(int8_t)imm), BANK_I) == NONE)
            return false;
    } else if (with_imm != NONE && b->kind == E_CONST && fits8(b->value) &&
               !((op == PNX_DIV || op == PNX_MOD) && b->value == 0)) { // a zero divisor keeps its fault at run time
        if (!reg_of(c, f->depth - 2, &ra) ||
            emit_def(c, PNX_ABC(with_imm, dst, ra, (uint8_t)(int8_t)b->value), BANK_I) == NONE)
            return false;
    } else {
        if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb) ||
            emit_def(c, PNX_ABC(op, dst, ra, rb), BANK_I) == NONE)
            return false;
    }
    f->depth -= 2;
    return push_slot(c, result);
}

static bool compare_word(comp *c, int which) {
    fn *f = c->f;
    if (!need(c, 2))
        return false;
    entry *a = &f->stack[f->depth - 2], *b = &f->stack[f->depth - 1];
    if (a->type != b->type)
        return type_error(c, "the two values compared must have the same type");
    if (a->type == TY_FLOAT) { // exact IEEE (D0111): a 0 or 1 in a register, so that no branch is inverted
        if (!settle(c, f->depth - 2) || !settle(c, f->depth - 1))
            return false;
        const uint32_t ra = slot_of(c, f->depth - 2), rb = slot_of(c, f->depth - 1);
        f->depth -= 2;
        const bool     swap = which == CMP_GT || which == CMP_GE;
        const uint32_t fl = which == CMP_EQ || which == CMP_NE ? PNX_FL_EQ : which == CMP_LT || which == CMP_GT ? PNX_FL_LT : PNX_FL_LE;
        if (emit_def(c, PNX_ABC(PNX_FLOP, ra, swap ? rb : ra, swap ? ra : rb), BANK_I) == NONE || emit(c, fl) == NONE)
            return false;
        if (which == CMP_NE) // not equal: the 0 of FL_EQ (a NaN is not equal to itself)
            return push(c, (entry){.type = TY_BOOL, .kind = E_COND, .op = PNX_JEQI, .a = (uint8_t)ra, .b = 0});
        return push_slot(c, TY_BOOL);
    }
    const uint32_t narrow = narrow_width(c, a->type);
    if (num_base(c, a->type) != TY_INT && narrow == NONE && a->type != TY_STR && which != CMP_EQ && which != CMP_NE)
        return type_error(c, "values of this type are compared with eq and ne only");
    entry e = {.type = TY_BOOL, .kind = E_COND};
    uint32_t ra, rb;
    if (narrow == PNX_W_64 && which != CMP_EQ && which != CMP_NE) { // u64: the unsigned order, as u_lt (RFC-0025)
        if (!settle(c, f->depth - 2) || !settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 2);
        rb = slot_of(c, f->depth - 1);
        f->depth -= 2;
        const bool     swap = which == CMP_GT || which == CMP_GE;
        const uint32_t op = which == CMP_LT || which == CMP_GT ? PNX_ULT : PNX_ULE;
        return emit_def(c, PNX_ABC(op, ra, swap ? rb : ra, swap ? ra : rb), BANK_I) != NONE && push_slot(c, TY_BOOL);
    }
    if (a->type == TY_STR && which != CMP_EQ && which != CMP_NE) { // byte order: compare, then test the sign
        if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb))
            return false;
        f->depth -= 2;
        const uint32_t dst = top_slot(c, BANK_I, 1);
        if (emit(c, PNX_ABC(PNX_SCMP, dst, ra, rb)) == NONE)
            return false;
        e.op = which == CMP_LT || which == CMP_LE ? PNX_JLTI : PNX_JGEI;
        e.a = (uint8_t)dst;
        e.b = which == CMP_LE || which == CMP_GT ? 1 : 0; // < 0 ; < 1 ; >= 1 ; >= 0
        return push(c, e);
    }
    if (a->type == TY_STR) {
        if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb))
            return false;
        e.op = which == CMP_EQ ? PNX_JSEQ : PNX_JSNE;
        e.a = (uint8_t)ra;
        e.b = (uint8_t)rb;
        f->depth -= 2;
        return push(c, e);
    }
    // a small literal on the right: the immediate forms
    int64_t imm = b->kind == E_CONST ? b->value : 0;
    bool    immediate = b->kind == E_CONST;
    if (immediate && (which == CMP_LE || which == CMP_GT)) {
        if (imm == INT64_MAX)
            immediate = false;
        else
            ++imm; // a <= k  is  a < k+1 ;  a > k  is  a >= k+1
    }
    if (immediate && fits8(imm)) {
        if (!reg_of(c, f->depth - 2, &ra))
            return false;
        e.op = which == CMP_EQ ? PNX_JEQI : which == CMP_NE ? PNX_JNEI
             : (which == CMP_LT || which == CMP_LE) ? PNX_JLTI : PNX_JGEI;
        e.a = (uint8_t)ra;
        e.b = (uint8_t)(int8_t)imm;
    } else {
        if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb))
            return false;
        const bool swap = which == CMP_GT || which == CMP_GE; // a > b is b < a ; a >= b is b <= a
        e.op = which == CMP_EQ ? PNX_JEQ : which == CMP_NE ? PNX_JNE
             : (which == CMP_LT || which == CMP_GT) ? PNX_JLT : PNX_JLE;
        e.a = (uint8_t)(swap ? rb : ra);
        e.b = (uint8_t)(swap ? ra : rb);
    }
    f->depth -= 2;
    return push(c, e);
}

static bool bool_word(comp *c, uint32_t op) {
    fn *f = c->f;
    if (!need(c, 2))
        return false;
    if (f->stack[f->depth - 2].type != TY_BOOL || f->stack[f->depth - 1].type != TY_BOOL)
        return type_error(c, "and, or take two bool values; the bit procedures are bit_and, bit_or");
    const uint32_t dst = slot_of(c, f->depth - 2);
    uint32_t ra, rb;
    if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb) ||
        emit_def(c, PNX_ABC(op, dst, ra, rb), BANK_I) == NONE)
        return false;
    f->depth -= 2;
    return push_slot(c, TY_BOOL);
}

static bool guard_op(comp *c, tid out);

// Like the built-in words below, this ends with the token after the word current.
static bool core_plain(comp *c, const core_word *w);

static bool core(comp *c, const core_word *w) {
    fn *f = c->f;
    uint32_t ra, rb;
    switch (w->kind) {
    case C_UNARY: { // int gives int
        if (!need(c, 1))
            return false;
        const uint32_t nw = narrow_width(c, f->stack[f->depth - 1].type);
        if (nw != NONE) { // a narrow type (RFC-0025): the bit words work at its width; the counts are int
            if (w->op == PNX_ABS)
                return type_error(c, "abs takes an int or a declared type over int; a narrow type has no abs");
            entry *e = &f->stack[f->depth - 1];
            const tid result = w->op == PNX_POPC || w->op == PNX_CLZ || w->op == PNX_CTZ ? TY_INT : e->type;
            const uint32_t dst = slot_of(c, f->depth - 1);
            const uint32_t un = w->op == PNX_BNOT ? PNX_NU_NOT : w->op == PNX_POPC ? PNX_NU_POPC : w->op == PNX_CLZ ? PNX_NU_CLZ
                              : w->op == PNX_CTZ ? PNX_NU_CTZ : PNX_NU_BSWAP;
            if (!reg_of(c, f->depth - 1, &ra))
                return false;
            if (nw == PNX_W_64 ? emit_def(c, PNX_ABC(w->op, dst, ra, 0), BANK_I) == NONE
                               : emit_def(c, PNX_ABC(PNX_NUN, dst, ra, 0), BANK_I) == NONE || emit(c, PNX_NX(un, nw)) == NONE)
                return false;
            e->kind = E_SLOT;
            e->src = 0;
            e->type = result;
            return advance(c);
        }
        if (f->stack[f->depth - 1].type != TY_INT &&
            !(w->op == PNX_ABS && num_base(c, f->stack[f->depth - 1].type) == TY_INT)) // abs keeps a declared type
            return type_error(c, "this procedure takes an int");
        const uint32_t dst = slot_of(c, f->depth - 1);
        if (!reg_of(c, f->depth - 1, &ra) || emit_def(c, PNX_ABC(w->op, dst, ra, 0), BANK_I) == NONE)
            return false;
        f->stack[f->depth - 1].kind = E_SLOT;
        f->stack[f->depth - 1].src = 0;
        return advance(c);
    }
    case C_UCMP:  // the two values compared as unsigned numbers
    case C_CHK: { // the arithmetic that fails instead of faulting
        if (!need(c, 2))
            return false;
        const tid ta = f->stack[f->depth - 2].type, tb = f->stack[f->depth - 1].type;
        tid result = TY_INT;
        uint32_t narrow = NONE;
        if (narrow_width(c, ta) != NONE || narrow_width(c, tb) != NONE) { // a narrow type (RFC-0025)
            narrow = narrow_width(c, ta);
            if (ta != tb || narrow == NONE)
                return type_error(c, "this procedure takes two values of one type: u8 with u8, int with int");
            if (w->kind == C_UCMP && narrow >= PNX_W_I8)
                return type_error(c, "u_lt, u_le, u_gt and u_ge take an int or an unsigned type; a signed type compares with lt");
            result = ta;
        } else if (w->kind == C_CHK && (is_dec(ta) || is_dec(tb))) { // dec(N) as add, sub, mul and div take it (RFC-0019)
            const bool same = ta == tb && (w->op == PNX_CHKADD || w->op == PNX_CHKSUB);
            const bool by_int = (w->op == PNX_CHKMUL && (ta == TY_INT || tb == TY_INT)) || (w->op == PNX_CHKDIV && tb == TY_INT);
            const bool both = w->op == PNX_CHKMUL && is_dec(ta) && is_dec(tb) && (ta - TY_DEC) + (tb - TY_DEC) <= 18;
            if (!same && !by_int && !both)
                return type_error(c, "a dec is added to and subtracted from the same dec(N), multiplied by an int or a "
                                     "dec, and divided by an int");
            result = both ? (tid)(TY_DEC + (ta - TY_DEC) + (tb - TY_DEC)) : is_dec(ta) ? ta : tb;
        } else if (tb != TY_INT || ta != TY_INT) {
            return type_error(c, "this procedure takes two int values");
        }
        if (!settle(c, f->depth - 2) || !settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 2);
        rb = slot_of(c, f->depth - 1);
        f->depth -= 2;
        if (w->kind == C_CHK && narrow != NONE) {
            const uint32_t fn_ = w->op == PNX_CHKADD ? PNX_NC_ADD : w->op == PNX_CHKSUB ? PNX_NC_SUB
                               : w->op == PNX_CHKMUL ? PNX_NC_MUL : PNX_NC_DIV;
            return settle_all(c) && emit(c, PNX_ABC(PNX_NCHK, ra, ra, rb)) != NONE && emit(c, PNX_NX(fn_, narrow)) != NONE &&
                   guard_op(c, result);
        }
        if (w->kind == C_CHK)
            return settle_all(c) && emit(c, PNX_ABC(w->op, ra, ra, rb)) != NONE && guard_op(c, result);
        const bool swap = w->op == CMP_GT || w->op == CMP_GE; // a > b is b < a
        const uint32_t op = w->op == CMP_LT || w->op == CMP_GT ? PNX_ULT : PNX_ULE;
        return emit_def(c, PNX_ABC(op, ra, swap ? rb : ra, swap ? ra : rb), BANK_I) != NONE && push_slot(c, TY_BOOL) &&
               advance(c);
    }
    case C_CLAMP: { // n lo hi clamp : lo when n is below it, hi when above
        if (!need(c, 3))
            return false;
        for (uint32_t k = 1; k <= 3; ++k) {
            if (f->stack[f->depth - k].type != TY_INT)
                return type_error(c, "clamp takes three int values: n lo hi clamp");
        }
        uint32_t lo, hi;
        if (!settle(c, f->depth - 3) || !reg_of(c, f->depth - 2, &lo) || !reg_of(c, f->depth - 1, &hi))
            return false;
        const uint32_t dst = slot_of(c, f->depth - 3);
        if (emit(c, PNX_ABC(PNX_JLE, lo, dst, 1)) == NONE || emit(c, PNX_ABC(PNX_MOVI, dst, lo, 0)) == NONE ||
            emit(c, PNX_ABC(PNX_JLE, dst, hi, 1)) == NONE || emit(c, PNX_ABC(PNX_MOVI, dst, hi, 0)) == NONE)
            return false;
        f->depth -= 2;
        f->def_at = NONE;
        return advance(c);
    }
    case C_SELECT: { // flag a b select : a when the flag is true, else b; no branch in the source
        if (!need(c, 3))
            return false;
        const tid type = f->stack[f->depth - 1].type;
        if (f->stack[f->depth - 3].type != TY_BOOL || f->stack[f->depth - 2].type != type)
            return type_error(c, "select takes a bool and two values of one type: flag a b select");
        uint32_t flag;
        if (!settle(c, f->depth - 3) || !settle(c, f->depth - 2) || !reg_of(c, f->depth - 1, &rb))
            return false;
        flag = slot_of(c, f->depth - 3);
        ra = slot_of(c, f->depth - 2);
        if (bank_of(type) == BANK_I) { // the result takes the flag's register
            if (emit(c, PNX_ABC(PNX_JEQI, flag, 0, 2)) == NONE || emit(c, PNX_ABC(PNX_MOVI, flag, ra, 0)) == NONE ||
                emit(c, PNX_AX(PNX_JMP, 1)) == NONE || emit(c, PNX_ABC(PNX_MOVI, flag, rb, 0)) == NONE)
                return false;
        } else if (emit(c, PNX_ABC(PNX_JNEI, flag, 0, 1)) == NONE || emit(c, PNX_ABC(PNX_MOVS, ra, rb, 0)) == NONE) {
            return false; // the result stays in a's register
        }
        f->depth -= 3;
        return push_slot(c, type) && advance(c);
    }
    default: break;
    }
    return core_plain(c, w) && advance(c);
}

static bool core_plain(comp *c, const core_word *w) {
    fn *f = c->f;
    switch (w->kind) {
    case C_STACK: return stack_word(c, w->op);
    case C_ARITH: return arith_word(c, w->op);
    case C_COMPARE: return compare_word(c, w->op);
    case C_BOOL: return bool_word(c, w->op);
    case C_NOT: {
        entry e;
        if (!pop_cond(c, &e))
            return false;
        cond_negate(&e);
        return push(c, e);
    }
    default: { // C_NEG
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type == TY_FLOAT)
            return type_error(c, "neg takes an int; a float is negated with f.neg");
        if (num_base(c, f->stack[f->depth - 1].type) != TY_INT)
            return type_error(c, "neg takes an int, or a value of a declared type over int");
        const uint32_t dst = slot_of(c, f->depth - 1);
        uint32_t ra;
        if (!reg_of(c, f->depth - 1, &ra) || emit_def(c, PNX_ABC(PNX_NEG, dst, ra, 0), BANK_I) == NONE)
            return false;
        f->stack[f->depth - 1].kind = E_SLOT;
        return true;
    }
    }
}

// ---- calls --------------------------------------------------------------------------------

static bool check_before_call(comp *c) {
    fn *f = c->f;
    uint32_t n = f->code.n - f->last_check + 2;
    if (n > 0xffffu)
        n = 0xffffu;
    if (emit(c, PNX_ABX(PNX_CHECK, 0, n)) == NONE)
        return false;
    f->last_check = f->code.n;
    return true;
}

// Checks the arguments on the stack against `s`, puts them into their registers and reports
// the first register of each bank. Leaves the arguments popped.
static bool released(comp *c, uint8_t serial);

// The name of a collection at stack position `p` takes no register; given to a word as its
// number it takes one of the I bank. The values above it in that bank move up one register.
static bool make_room(comp *c, uint32_t p) {
    fn *f = c->f;
    for (uint32_t q = p + 1; q < f->depth; ++q) {
        if (bank_of(f->stack[q].type) == BANK_I && !settle(c, q))
            return false;
    }
    for (uint32_t q = f->depth; q-- > p + 1;) {
        if (bank_of(f->stack[q].type) != BANK_I)
            continue;
        const uint32_t from = slot_of(c, q);
        if (emit(c, PNX_ABC(PNX_MOVI, from + 1, from, 0)) == NONE)
            return false;
    }
    return true;
}

// `lent`: the word called is known here and checked when the source is read: a shared
// collection may go to a parameter it only reads (call_word records the site).
// An index given to `index T RECORD.FIELD` (RFC-0065): over exactly the table given for T, by that field. A global
// index names its table; an index a parameter takes names the caller's parameter its own signature pairs it with.
static bool index_pairs(comp *c, const rtype *r, const entry *ix, const entry *table) {
    const globalsym *g = gsym(c, (uint32_t)ix->value);
    const uint32_t over = g->kind == GK_INDEX ? g->table : NONE, key = g->kind == GK_INDEX ? g->key : NONE;
    if (g->kind != GK_INDEX || table->type != TY_COLL || over == NONE || over != (uint32_t)table->value ||
        key != ((const record *)c->records.ptr + r->record)->first + r->cell)
        return type_error(c, "the index given here is not over the table given for its table parameter, or has another key field");
    return true;
}

static bool call_args(comp *c, const sig *s, uint32_t base[2], bool lent) {
    fn *f = c->f;
    entry given[MAX_PARAMS]; // as given: an index is checked against its table, which is retyped before it
    for (uint32_t k = 0; k < s->n_in && f->depth - f->floor >= s->n_in; ++k)
        given[k] = f->stack[f->depth - s->n_in + k];
    for (uint32_t k = 0; k < s->n_in && f->depth - f->floor >= s->n_in; ++k) {
        if (s->in[k] == TY_BUF) { // a buffer goes to a host word as its number
            entry *e = &f->stack[f->depth - s->n_in + k];
            if (e->type != TY_COLL || gsym(c, e->value)->kind != GK_BUFFER)
                return type_error(c, "this host procedure takes a buffer here");
            if (e->kind != E_LOCAL && gsym(c, e->value)->shared)
                return type_error(c, "a shared buffer is read-only: it is not given to a host procedure, which may write it");
            if (e->kind == E_LOCAL && !read_only(c, (uint32_t)e->value)) // the host word may change the parameter
                return false;
            if (!make_room(c, f->depth - s->n_in + k))
                return false;
            *e = e->kind == E_LOCAL ? (entry){.type = TY_BUF, .kind = E_LOCAL, .reg = e->reg}
                                    : (entry){.type = TY_BUF, .kind = E_CONST, .value = e->value};
        } else if (is_row(s->in[k]) && f->stack[f->depth - s->n_in + k].type == TY_COLL) {
            return type_error(c, "this parameter takes one row of a table; a parameter that takes the whole table is "
                                 "written list RECORD or array RECORD");
        } else if (is_ref(s->in[k])) { // a collection goes to a word as its number (RFC-0018)
            entry *e = &f->stack[f->depth - s->n_in + k];
            if (e->type != TY_COLL)
                return type_error(c, "this parameter takes an array, list, queue, buffer, pool or index: give its name");
            const globalsym *g = gsym(c, (uint32_t)e->value);
            const rtype     *r = (const rtype *)c->rtypes.ptr + (s->in[k] - TY_REF);
            if (r->kind == GK_INDEX && !index_pairs(c, r, e, &given[r->strcap]))
                return false;
            g = gsym(c, (uint32_t)e->value);
            if (e->kind != E_LOCAL && g->shared && !lent)
                return type_error(c, "a shared collection is read-only: it is not given to the procedure a block value "
                                     "names, which may change it");
            if (r->kind == GK_INDEX ? g->kind != GK_INDEX
                : g->kind != r->kind || g->record != r->record || g->strcap != r->strcap ||
                (r->record == NONE && r->kind != GK_BUFFER && (g->strcap ? TY_STR : g->type) != r->cell))
                return type_error(c, "the collection given here is of another kind, or holds another type, than the "
                                     "parameter says");
            if (!make_room(c, f->depth - s->n_in + k))
                return false;
            *e = e->kind == E_LOCAL ? (entry){.type = s->in[k], .kind = E_LOCAL, .reg = e->reg}
                                    : (entry){.type = s->in[k], .kind = E_CONST, .value = e->value};
        }
    }
    c->sink = true;
    if (!need(c, s->n_in))
        return false;
    const uint32_t first = f->depth - s->n_in;
    for (uint32_t k = 0; k < s->n_in; ++k) {
        if (f->stack[first + k].type != s->in[k])
            return type_error(c, "an argument has another type than the procedure's signature asks for");
        if (s->in_owned[k] ? !give(c, first + k) : f->stack[first + k].owned)
            return type_error(c, s->in_owned[k] ? "this parameter takes an owned value; what is given here is not one"
                                                : "an owned value is lent from a local, not straight from the stack");
    }
    for (uint32_t k = first; k < f->depth; ++k) {
        if (!settle(c, k))
            return false;
    }
    f->depth = first;
    for (uint32_t k = 0; k < s->n_in; ++k) { // the word may release a mark given to it
        if (s->in[k] == TY_MARK && s->in_owned[k] && !released(c, f->stack[first + k].born))
            return false;
    }
    base[BANK_I] = top_slot(c, BANK_I, 0);
    base[BANK_S] = top_slot(c, BANK_S, 0);
    return true;
}

static void count_sig(const sig *s, uint32_t in[2], uint32_t out[2]) {
    in[0] = in[1] = out[0] = out[1] = 0;
    for (uint32_t k = 0; k < s->n_in; ++k)
        ++in[bank_of(s->in[k])];
    for (uint32_t k = 0; k < s->n_out; ++k)
        ++out[bank_of(s->out[k])];
}

// Pushes the results of a call. A host word leaves its results after its arguments; the stack
// wants them where the arguments were.
static bool push_results(comp *c, const sig *s, const uint32_t base[2], const uint32_t in[2], bool host) {
    uint32_t seen[2] = {0, 0};
    for (uint32_t k = 0; k < s->n_out; ++k) { // a mark given back is a new one: made after the call's values
        if (s->out[k] == TY_MARK) {
            if (c->f->marks == UINT8_MAX)
                return syntax(c, "a procedure makes at most 255 marks");
            ++c->f->marks;
            break;
        }
    }
    for (uint32_t k = 0; k < s->n_out; ++k) {
        const int bank = bank_of(s->out[k]);
        if (!push_slot(c, s->out[k]))
            return false;
        c->f->stack[c->f->depth - 1].owned = s->out_owned[k];
        if (host && in[bank] && !move_slot(c, s->out[k], base[bank] + seen[bank], base[bank] + in[bank] + seen[bank]))
            return false;
        ++seen[bank];
    }
    return true;
}

static bool emit_return(comp *c);
static bool emit_defers(comp *c, uint32_t from);
static bool defers_from(const fn *f, uint32_t from);
static void save_owns(const fn *f, lstate *out);
static void restore_owns(fn *f, const lstate *from, uint32_t count);
static block *open_block(comp *c, uint8_t kind);
static void snapshot(const fn *f, shot *out);
static bool name_is_free(comp *c, name n);

// The word after a call that can fail (RFC-0008 section 7.2). The call has been emitted; the
// next instruction is the one that runs on failure and is skipped on success. The current
// token is the guard.
static bool guard(comp *c, const sig *s, const uint32_t base[2], const uint32_t in[2], bool host) {
    fn *f = c->f;
    if (c->in_defer && (is_word(c, PNX_KW_or_fail) || is_word(c, PNX_KW_or_return)))
        return syntax(c, "a defer does not leave the procedure; a failure in it is taken with or_else");
    inl_ctx *x = active_ctx(c); // RFC-0063: in an expansion, or_fail and or_return leave the expansion
    if (x && is_word(c, PNX_KW_or_return) && x->kind == IN_BLOCK)
        return syntax(c, "a block given to an inline procedure ends at its end or fails: it does not return");
    if (x && (is_word(c, PNX_KW_or_fail) || is_word(c, PNX_KW_or_return))) {
        const bool returns = is_word(c, PNX_KW_or_return);
        uint32_t handler = NONE, resume = NONE;
        const uint32_t before = f->depth;
        if (!jump_later(c, &handler) || !push_results(c, s, base, in, host) || !jump_later(c, &resume))
            return false;
        const uint32_t after = f->depth;
        entry results[MAX_STACK];
        __builtin_memcpy(results, f->stack + before, (after - before) * sizeof(entry));
        land(c, &handler);
        f->depth = before;
        lstate states[MAX_LOCALS];
        save_owns(f, states);
        if (returns ? !inline_return(c, x) : !inline_fail(c, x, 0, true))
            return false;
        restore_owns(f, states, f->n_locals);
        __builtin_memcpy(f->stack + before, results, (after - before) * sizeof(entry));
        f->depth = after;
        land(c, &resume);
        return advance(c);
    }
    if (is_word(c, PNX_KW_or_fail)) {
        if (f->is_top || !f->sig->fails)
            return type_error(c, "or_fail passes the failure on, so this procedure needs `or fail` in its signature");
        if (!f->n_defers)
            return nothing_owned(c) && emit(c, PNX_ABC(PNX_RETF, 0, 0, 0)) != NONE &&
                   push_results(c, s, base, in, host) && advance(c);
        // with defers: on failure keep the error, run the defers, then fail with it
        uint32_t handler = NONE, resume = NONE;
        const uint32_t before = f->depth;
        if (!jump_later(c, &handler) || !push_results(c, s, base, in, host) || !jump_later(c, &resume))
            return false;
        const uint32_t after = f->depth;
        entry results[MAX_STACK]; // the stub below works where the results lie on the other path
        __builtin_memcpy(results, f->stack + before, (after - before) * sizeof(entry));
        land(c, &handler);
        f->depth = before;
        lstate states[MAX_LOCALS];
        save_owns(f, states);
        if (!push_slot(c, TY_ERR))
            return false;
        const uint32_t keep = slot_of(c, f->depth - 1);
        c->leaving = true;
        const bool ran = emit(c, PNX_ABX(PNX_GETFAIL, keep, 1)) != NONE && emit_defers(c, 0);
        c->leaving = false;
        if (!ran)
            return false;
        --f->depth;
        if (!nothing_owned(c) || emit(c, PNX_ABC(PNX_FAILR, keep, 1, 0)) == NONE)
            return false;
        restore_owns(f, states, f->n_locals);
        __builtin_memcpy(f->stack + before, results, (after - before) * sizeof(entry));
        f->depth = after;
        land(c, &resume);
        return advance(c);
    }
    const bool returns = is_word(c, PNX_KW_or_return);
    if (!returns && !is_word(c, PNX_KW_or_else))
        return type_error(c, "a procedure that can fail is followed by or_fail, or_return or or_else");
    if (returns && f->is_top)
        return syntax(c, "or_return belongs inside a definition");
    uint32_t handler = NONE, resume = NONE;
    const uint32_t before = f->depth;
    if (!jump_later(c, &handler) || !push_results(c, s, base, in, host))
        return false;
    if (returns) { // on failure: return with the stack as it was without the results
        const uint32_t after = f->depth;
        if (!jump_later(c, &resume))
            return false;
        land(c, &handler);
        f->depth = before;
        uint8_t states[MAX_LOCALS]; // the return may give owned locals away; the path that goes on keeps them
        for (uint32_t k = 0; k < f->n_locals; ++k)
            states[k] = f->locals[k].state;
        if (!emit_return(c))
            return false;
        for (uint32_t k = 0; k < f->n_locals; ++k)
            f->locals[k].state = states[k];
        f->depth = after;
        land(c, &resume);
        return advance(c);
    }
    // or_else [ ( e ) ] body end : the body runs on failure and leaves what the word would have
    block *b = open_block(c, B_ORELSE);
    if (!b)
        return false;
    snapshot(f, &b->out);
    b->has_out = true;
    b->in.depth = (uint8_t)before;
    b->floor_mark = f->floor;
    f->depth = before;
    if (!jump_later(c, &b->exits))
        return false;
    land(c, &handler);
    if (!advance(c))
        return false;
    if (c->tok.kind == PNX_T_LPAREN)
        return syntax(c, "or_else takes the failure with to: or_else to e ... end");
    if (is_word(c, PNX_KW_to)) { // or_else to e ... end: the failure is kept in e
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
        if (emit(c, PNX_ABX(PNX_GETFAIL, l->reg, 0)) == NONE || !debug_local(c, l, f->code.n))
            return false;
        return advance(c);
    }
    // or_else body end (RFC-0064 I3): no failure code; the body takes nothing from below where it began
    b->bare_else = true;
    f->floor = f->depth;
    return true;
}

// Both call functions end with the token after the word (and after its guard) current.
// Calls a word of the source: `index` is its number, or FWD_MARK and the number of its forward
// declaration.
static bool call_word(comp *c, const sig *sp, uint32_t index) {
    const sig s = *sp;
    uint32_t base[2], in[2], out[2];
    fn *const g = c->f;
    for (uint32_t k = 0; k < s.n_in && g->depth >= s.n_in; ++k) { // collections given to parameters (RFC-0018)
        const entry e = g->stack[g->depth - s.n_in + k];
        if (!is_ref(s.in[k]) || e.type != TY_COLL)
            continue;
        if (e.value < REF_GLOBAL && gsym(c, (uint32_t)e.value)->shared) { // the word must only read it
            trunc_site *t = vec_push(c, &c->lends, sizeof *t);
            if (!t)
                return false;
            *t = (trunc_site){(uint32_t)e.value, c->tok.line, c->tok.column, index, k};
        }
        if (e.value < REF_GLOBAL && gsym(c, (uint32_t)e.value)->kind != GK_LIST && gsym(c, (uint32_t)e.value)->kind != GK_ARRAY)
            continue; // the rows of an array move too (arr.reverse, arr.copy)
        if (e.value < REF_GLOBAL) {
            trunc_site *t = vec_push(c, &c->truncs, sizeof *t);
            if (!t)
                return false;
            *t = (trunc_site){(uint32_t)e.value, c->tok.line, c->tok.column, index, k};
        } else if (g == c->word_fn && ref_local(c, (uint32_t)e.value - REF_GLOBAL)) {
            trunc_edge *t = vec_push(c, &c->tedges, sizeof *t);
            if (!t)
                return false;
            *t = (trunc_edge){c->def_index, (uint32_t)(ref_local(c, (uint32_t)e.value - REF_GLOBAL) - g->locals), index, k};
        }
    }
    if (!call_args(c, &s, base, true) || (s.fails && !settle_all(c)))
        return false;
    count_sig(&s, in, out);
    (void)top_slot(c, BANK_I, in[0] > out[0] ? in[0] : out[0]);
    (void)top_slot(c, BANK_S, in[1] > out[1] ? in[1] : out[1]);
    if (!check_before_call(c) || emit(c, PNX_ABC(PNX_CALL, base[BANK_I], base[BANK_S], 0)) == NONE ||
        emit(c, index) == NONE || !advance(c))
        return false;
    if (s.fails)
        return guard(c, &s, base, in, false);
    if (!push_results(c, &s, base, in, false))
        return false;
    fn *f = c->f;
    bool same = !f->is_top && !f->sig->fails && f->sig->n_out == s.n_out;
    for (uint32_t k = 0; same && k < s.n_out; ++k)
        same = f->sig->out[k] == s.out[k] && f->sig->out_owned[k] == s.out_owned[k];
    if (same) {
        f->tail_at = f->code.n - 2;
        f->tail_word = index;
        f->tail_base[0] = base[0];
        f->tail_base[1] = base[1];
        f->tail_in[0] = in[0];
        f->tail_in[1] = in[1];
        f->tail_depth = f->depth;
    }
    return true;
}

static bool call_host(comp *c, uint32_t host) {
    sig s;
    if (!host_sig(c, &c->st->hosts[host], &s))
        return false;
    uint32_t import = NONE;
    const uint32_t *all = c->imports.ptr;
    for (uint32_t k = 0; k < c->imports.n; ++k) {
        if (all[k] == host)
            import = k;
    }
    if (import == NONE) {
        uint32_t *slot = vec_push(c, &c->imports, sizeof(uint32_t));
        if (!slot)
            return false;
        *slot = host;
        import = c->imports.n - 1;
    }
    uint32_t base[2], in[2], out[2];
    if (!call_args(c, &s, base, false) || (s.fails && !settle_all(c)))
        return false;
    count_sig(&s, in, out);
    (void)top_slot(c, BANK_I, in[0] + out[0]);
    (void)top_slot(c, BANK_S, in[1] + out[1]);
    if (!check_before_call(c) ||
        emit(c, PNX_ABC(s.fails ? PNX_HCALLF : PNX_HCALL, base[BANK_I], base[BANK_S], 0)) == NONE ||
        emit(c, import) == NONE || !advance(c))
        return false;
    return s.fails ? guard(c, &s, base, in, true) : push_results(c, &s, base, in, true);
}

// ---- storing ------------------------------------------------------------------------------

// Pops the top value into register `reg` of its bank.
static bool write_reg(comp *c, uint32_t reg) {
    fn *f = c->f;
    const uint32_t top = f->depth - 1;
    const entry    e = f->stack[top];
    const int      bank = bank_of(e.type);
    bool ok = true;
    switch (e.kind) {
    case E_SLOT: {
        const uint32_t from = slot_of(c, top);
        if (f->def_at != NONE && f->def_bank == bank && f->def_reg == from) {
            uint32_t *w = code_at(f, f->def_at); // the instruction that made the value writes the target
            *w = (*w & ~0xff00u) | reg << 8;
            f->def_at = NONE;
        } else {
            ok = move_slot(c, e.type, reg, from);
        }
        break;
    }
    case E_LOCAL:
        if (e.reg != reg)
            ok = move_slot(c, e.type, reg, e.reg);
        break;
    case E_CONST: ok = load_int(c, reg, e.value); break;
    default: ok = cond_value(c, &e, reg); break;
    }
    f->def_at = NONE;
    --f->depth;
    return ok;
}

// RFC-0032: a store into a str(N) place followed by a guard fails with err.range when the text is
// longer than N, and leaves the place as it was. The current token is the name of the place.
static bool guard_follows(comp *c) {
    pnx_lexer lx = *c->lx;
    pnx_token t;
    return pnx_lex_next(&lx, &t) && t.kind == PNX_T_RESERVED &&
           (t.word == PNX_KW_or_fail || t.word == PNX_KW_or_return || t.word == PNX_KW_or_else);
}

// Before the store: everything is in its register, then the length of S[text] is compared with
// `cap`; a text too long jumps to *too_long. `scratch` is an integer register above the stack.
static bool text_check(comp *c, uint32_t text, uint32_t cap, uint32_t scratch, uint32_t *too_long) {
    if (!settle_all(c) || emit(c, PNX_ABC(PNX_SLEN, scratch, text, 0)) == NONE ||
        emit(c, PNX_ABX(PNX_LOADI, scratch + 1, cap)) == NONE ||
        emit(c, PNX_ABC(PNX_JLE, scratch, scratch + 1, 1)) == NONE)
        return false;
    return jump_later(c, too_long);
}

// After the store, which has taken its values off the stack: the store skips the failure word;
// a text too long sets err.range and comes to it. The current token is still the place's name.
static bool text_guard(comp *c, uint32_t *too_long) {
    fn *f = c->f;
    if (emit(c, PNX_AX(PNX_JMP, 2)) == NONE) // over SETFAIL and the guard's failure word
        return false;
    land(c, too_long);
    if (emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_RANGE)) == NONE)
        return false;
    f->def_at = NONE;
    c->took_guard = true;
    return guard_op(c, TY_NONE);
}

// The token after a store: the guard took it already, or it is the next word.
static bool past_store(comp *c) {
    if (c->took_guard) {
        c->took_guard = false;
        return true;
    }
    return advance(c);
}

static bool store_local(comp *c, name n) {
    fn *f = c->f;
    c->sink = true;
    if (!need(c, 1))
        return false;
    const uint32_t top = f->depth - 1;
    entry    e = f->stack[top];
    if (e.type == TY_ARGS)
        return type_error(c, "an args is only a parameter: it is not stored in a local or a global, and not given back");
    const int bank = bank_of(e.type);
    // `to NAME` stores into a local; a global is written with `set NAME` (D0042), which comes here
    // with path_global given
    const uint32_t g = c->path_global;
    if (g == NONE && !find_local(f, n) && find_global(c, n) != NONE)
        return type_error(c, "this name is a global; a global is written with set: value set name");
    if (g != NONE && gsym(c, g)->kind != GK_SCALAR) { // value index set names
        const globalsym *sym = gsym(c, g);
        uint32_t rv, ri;
        if (!need(c, 2))
            return false;
        if (sym->record != NONE)
            return type_error(c, "a table of records is written field by field: value row to record.field");
        if (sym->kind != GK_ARRAY && sym->kind != GK_LIST)
            return type_error(c, "set writes a cell of an array or a list");
        if (f->stack[top].type != TY_INT || f->stack[top - 1].type != sym->type)
            return type_error(c, "a cell is stored as: value index set name, with the value of the cell's type");
        if (!reg_of(c, top - 1, &rv) || !reg_of(c, top, &ri))
            return false;
        (void)give(c, top - 1); // storing into a cell hands an owned row over, as into a field
        if (sym->strcap) { // the bytes are copied into the cell
            const uint32_t row = top_slot(c, BANK_I, 2);
            uint32_t too_long = NONE;
            const bool guarded = guard_follows(c);
            if ((guarded && !text_check(c, rv, sym->strcap, row, &too_long)) ||
                emit_g(c, PNX_ROW, row, ri, g) == NONE || emit(c, PNX_ABC(PNX_FSETS, rv, row, 0)) == NONE ||
                emit(c, PNX_FIELD(g, 0, sym->strcap)) == NONE)
                return false;
            f->depth -= 2;
            return !guarded || text_guard(c, &too_long);
        }
        if (emit_g(c, PNX_ASET, rv, ri, g) == NONE)
            return false;
        f->depth -= 2;
        return true;
    }
    if (g != NONE) { // a scalar global
        const globalsym *sym = (const globalsym *)c->globals.ptr + g;
        uint32_t reg;
        if (sym->type != e.type)
            return type_error(c, "this global has another type than the value stored into it");
        if (!reg_of(c, top, &reg))
            return false;
        (void)give(c, top); // storing into a global hands an owned value over
        if (sym->strcap) {
            const uint32_t one = top_slot(c, BANK_I, 2);
            uint32_t too_long = NONE;
            const bool guarded = guard_follows(c);
            if ((guarded && !text_check(c, reg, sym->strcap, one, &too_long)) ||
                emit(c, PNX_ABX(PNX_LOADI, one, 1)) == NONE || emit(c, PNX_ABC(PNX_FSETS, reg, one, 0)) == NONE ||
                emit(c, PNX_FIELD(g, 0, sym->strcap)) == NONE)
                return false;
            --f->depth;
            return !guarded || text_guard(c, &too_long);
        }
        if (emit(c, PNX_ABX(PNX_SETG, reg, g)) == NONE) {
            return false;
        }
        --f->depth;
        return true;
    }
    local *l = find_local(f, n);
    if (!l) {
        if (f->is_top)
            return type_error(c, "outside a definition `to` makes no new local; a global is written with set");
        if (!name_is_free(c, n))
            return false;
        if (f->n_locals == MAX_LOCALS || f->nloc[bank] >= SLOT0 - 1)
            return syntax(c, "too many local variables in this procedure");
        l = &f->locals[f->n_locals++];
        *l = (local){.name = n, .type = e.type, .reg = f->nloc[bank]++, .drec = NONE};
        if (f->nloc[bank] > f->maxloc[bank])
            f->maxloc[bank] = f->nloc[bank];
        l->state = give(c, top) ? L_OWNS : L_PLAIN;
    } else {
        if (is_ref(l->type)) // a collection parameter names a collection: its cells are stored with set
            return type_error(c, "this is a collection parameter; a cell of it is stored as: value index set name");
        if (local_ro(f, l)) // RFC-0063
            return type_error(c, "the block's list names this local for reading; one it stores into is listed with to: do (to n) ... end");
        if (l->type != e.type)
            return type_error(c, "this local variable has another type than the value stored into it");
        const bool same = f->stack[top].src == (uint8_t)(l - f->locals + 1);
        if (!same) {
            if (l->state == L_OWNS)
                return type_error(c, "this local still holds an owned value; give that on first");
            l->state = give(c, top) ? L_OWNS : L_PLAIN;
        }
        l->stored = true;
        // values on the stack that were read from this local must keep the old value
        for (uint32_t k = 0; k < top; ++k) {
            if (f->stack[k].kind == E_LOCAL && bank_of(f->stack[k].type) == bank && f->stack[k].reg == l->reg &&
                !settle(c, k))
                return false;
        }
    }
    l->born = e.born;
    l->stale = false;
    if (!write_reg(c, l->reg))
        return false;
    return l->drec != NONE || debug_local(c, l, f->code.n); // a new local holds its value from here
}

// record.field : reads the field of the row on top of the stack, or (after `to`) stores the
// value below the row into it. The current token is the path.
static bool field_access(comp *c, bool write) {
    fn *f = c->f;
    const name path = tok_name(c);
    uint32_t dot = 0;
    while (path.text[dot] != '.')
        ++dot;
    const uint32_t r = find_record_any(c, (name){path.text, dot});
    if (r == NONE)
        return error(c, PINAX_ERR_NOT_FOUND, "this path names neither a module in use nor a record");
    const field *fd = find_field(c, r, (name){path.text + dot + 1, path.length - dot - 1});
    if (!fd)
        return error(c, PINAX_ERR_NOT_FOUND, "the record has no field of this name");
    c->sink = write;
    if (!need(c, write ? 2 : 1))
        return false;
    const uint32_t top = f->depth - 1;
    const tid      row = f->stack[top].type;
    if (f->stack[top].owned)
        return type_error(c, "an owned row is kept in a local before its fields are used");
    if (!is_row(row) || gsym(c, row_global(row))->record != r)
        return type_error(c, "a field is reached through a row of a table of that record: row record.field");
    const uint32_t table = row_global(row);
    const uint32_t where = PNX_FIELD(table, fd->offset, fd->extra);
    uint32_t rr, rv;
    if (write) {
        if (f->stack[top - 1].type != fd->type)
            return type_error(c, "the value has another type than the field");
        uint32_t too_long = NONE;
        const bool guarded = fd->is_str && guard_follows(c);
        if (!reg_of(c, top - 1, &rv) || !reg_of(c, top, &rr) ||
            (guarded && !text_check(c, rv, fd->extra, top_slot(c, BANK_I, 2), &too_long)) ||
            emit(c, PNX_ABC(fd->is_str ? PNX_FSETS : PNX_FSET, rv, rr, 0)) == NONE || emit(c, where) == NONE)
            return false;
        (void)give(c, top - 1); // storing into a field hands an owned value over
        f->depth -= 2;
        return !guarded || text_guard(c, &too_long);
    }
    if (!reg_of(c, top, &rr))
        return false;
    --f->depth;
    if (!push_slot(c, fd->type))
        return false;
    const uint32_t at = emit_def(c, PNX_ABC(fd->is_str ? PNX_FGETS : PNX_FGET, slot_of(c, f->depth - 1), rr, 0),
                                 bank_of(fd->type));
    return at != NONE && emit(c, where) != NONE;
}

// to name | to ( a , b , c )
static bool store(comp *c) {
    if (!advance(c))
        return false;
    if (c->tok.kind == PNX_T_NAME) {
        const name n = tok_name(c);
        return store_local(c, n) && past_store(c);
    }
    if (c->tok.kind == PNX_T_LPAREN)
        return syntax(c, "to takes one name at a time: to (a, b) is written to b to a");
    if (c->tok.kind == PNX_T_LPAREN) {
        name     names[MAX_PARAMS];
        uint32_t count = 0;
        if (!advance(c))
            return false;
        for (;;) {
            if (c->tok.kind != PNX_T_NAME || count == MAX_PARAMS)
                return count < MAX_PARAMS ? name_due(c, "a list of names is expected: to (a, b)")
                                          : syntax(c, "a list of names is expected: to (a, b)");
            names[count++] = tok_name(c);
            if (!advance(c))
                return false;
            if (c->tok.kind == PNX_T_RPAREN)
                break;
            if (c->tok.kind != PNX_T_COMMA)
                return syntax(c, "names are separated by commas");
            if (!advance(c))
                return false;
        }
        for (uint32_t k = count; k-- > 0;) { // the rightmost name takes the top value
            if (!store_local(c, names[k]))
                return false;
        }
        return advance(c);
    }
    if (c->tok.kind == PNX_T_PATH) {
        const name path = tok_name(c);
        uint32_t dot = 0;
        while (path.text[dot] != '.')
            ++dot;
        name real;
        const uint32_t m = module_of(c, (name){path.text, dot}, &real) ? source_module(c, real) : NONE;
        if (m != NONE)
            return type_error(c, "a global of a module is written with set: value set module.name");
        return field_access(c, true) && past_store(c);
    }
    return name_due(c, "to is followed by a name or a list of names");
}

// set NAME | set module.NAME : stores into a declared global (D0042); `to` stores into locals
static bool set_global(comp *c) {
    if (!advance(c))
        return false;
    if (c->tok.kind == PNX_T_NAME) {
        const name n = tok_name(c);
        const local *l = find_local(c->f, n);
        uint32_t g = l && is_ref(l->type) ? REF_GLOBAL + l->reg : find_global(c, n); // a cell of a collection parameter
        if (l && !is_ref(l->type))
            g = NONE;
        if (g == NONE)
            return error(c, find_local(c->f, n) ? PINAX_ERR_TYPE : PINAX_ERR_NOT_FOUND,
                         find_local(c->f, n) ? "set writes a global; a local is written with to"
                                             : "set writes a declared global; there is none of this name");
        c->path_global = g;
        const bool ok = store_local(c, n);
        c->path_global = NONE;
        return ok && past_store(c);
    }
    if (c->tok.kind == PNX_T_PATH) {
        const name path = tok_name(c);
        uint32_t dot = 0;
        while (path.text[dot] != '.')
            ++dot;
        name real;
        const uint32_t m = module_of(c, (name){path.text, dot}, &real) ? source_module(c, real) : NONE;
        if (m == NONE)
            return error(c, PINAX_ERR_NOT_FOUND, "set takes a global, or a global a module in use exports");
        const name n = {path.text + dot + 1, path.length - dot - 1};
        const uint32_t k = name_first(c, &c->ix_globals, &c->globals, sizeof(globalsym), n, 0, c->base.globals,
                                      globalsym_from, m);
        if (k != NONE) {
            c->path_global = k;
            const bool ok = store_local(c, n);
            c->path_global = NONE;
            return ok && past_store(c);
        }
        return error(c, PINAX_ERR_NOT_FOUND, "the module exports no global of this name");
    }
    return syntax(c, "set is followed by the name of a global");
}

// text fits PLACE (RFC-0034): the text on top fits the str(N) place PLACE - a field, a global, or
// the cells of an array or a list - and is taken; a text over N bytes fails with err.range. It is
// the check of a guarded store (RFC-0032) without the store. The current token is `fits`.
static bool fits(comp *c) {
    fn *f = c->f;
    if (!advance(c))
        return false;
    uint32_t cap = 0;
    if (c->tok.kind == PNX_T_NAME) {
        const name   n = tok_name(c);
        const local *l = find_local(f, n);
        const uint32_t g = l ? (is_ref(l->type) ? REF_GLOBAL + l->reg : NONE) : find_global(c, n);
        if (g == NONE)
            return error(c, l ? PINAX_ERR_TYPE : PINAX_ERR_NOT_FOUND,
                         l ? "fits names a place a store keeps; a local holds a text of any length"
                           : "fits names a declared global, array or list; there is none of this name");
        if (gsym(c, g)->record == NONE)
            cap = gsym(c, g)->strcap;
    } else if (c->tok.kind == PNX_T_PATH) {
        const name path = tok_name(c);
        uint32_t dot = 0;
        while (path.text[dot] != '.')
            ++dot;
        name real;
        const uint32_t m = module_of(c, (name){path.text, dot}, &real) ? source_module(c, real) : NONE;
        if (m != NONE) {
            const uint32_t g = name_first(c, &c->ix_globals, &c->globals, sizeof(globalsym),
                                          (name){path.text + dot + 1, path.length - dot - 1}, 0, c->base.globals,
                                          globalsym_from, m);
            if (g == NONE)
                return error(c, PINAX_ERR_NOT_FOUND, "the module exports no global of this name");
            if (gsym(c, g)->record == NONE)
                cap = gsym(c, g)->strcap;
        } else {
            const uint32_t r = find_record_any(c, (name){path.text, dot});
            if (r == NONE)
                return error(c, PINAX_ERR_NOT_FOUND, "this path names neither a module in use nor a record");
            const field *fd = find_field(c, r, (name){path.text + dot + 1, path.length - dot - 1});
            if (!fd)
                return error(c, PINAX_ERR_NOT_FOUND, "the record has no field of this name");
            if (fd->is_str)
                cap = fd->extra;
        }
    } else
        return name_due(c, "fits is followed by a place: text fits record.field, or the name of a global");
    if (cap == 0)
        return type_error(c, "fits names a place of type str(N): record.field, a global, or an array or a list");
    if (!need(c, 1))
        return false;
    const uint32_t top = f->depth - 1;
    if (f->stack[top].type != TY_STR)
        return type_error(c, "fits takes a text: text fits place");
    uint32_t reg, too_long = NONE;
    if (!reg_of(c, top, &reg) || !text_check(c, reg, cap, top_slot(c, BANK_I, 2), &too_long))
        return false;
    --f->depth;
    return text_guard(c, &too_long) && past_store(c);
}

// ---- control ------------------------------------------------------------------------------

static void snapshot(const fn *f, shot *out) {
    out->hidden = out->owned = 0;
    for (uint32_t k = 0; k < f->depth; ++k) {
        out->types[k] = f->stack[k].type;
        out->born[k] = f->stack[k].born;
        if (f->stack[k].hidden)
            out->hidden |= (uint64_t)1 << k;
        if (f->stack[k].owned)
            out->owned |= (uint64_t)1 << k;
    }
    out->depth = (uint8_t)f->depth;
}

static void restore(fn *f, const shot *from) {
    for (uint32_t k = 0; k < from->depth; ++k)
        f->stack[k] = (entry){.type = from->types[k], .kind = E_SLOT, .hidden = (from->hidden >> k & 1u) != 0,
                              .owned = (from->owned >> k & 1u) != 0, .born = from->born[k]};
    f->depth = from->depth;
}

// Where two paths meet, a value counts as made as late as on either path, and a mark as
// early: what a release then refuses covers both.
static uint8_t merged_born(tid type, uint8_t a, uint8_t b) {
    return type == TY_MARK ? (a < b ? a : b) : (a > b ? a : b);
}

// The stacks of two paths agree; when they do, the two are merged into both.
static bool same_stack(fn *f, shot *as) {
    if (f->depth != as->depth)
        return false;
    for (uint32_t k = 0; k < as->depth; ++k) {
        if (f->stack[k].type != as->types[k] || f->stack[k].owned != ((as->owned >> k & 1u) != 0))
            return false;
    }
    for (uint32_t k = 0; k < as->depth; ++k)
        f->stack[k].born = as->born[k] = merged_born(as->types[k], f->stack[k].born, as->born[k]);
    return true;
}

// The state of the locals (what they own) is part of what must agree where paths meet.
static void save_owns(const fn *f, lstate *out) {
    for (uint32_t k = 0; k < f->n_locals; ++k)
        out[k] = (lstate){f->locals[k].state, f->locals[k].born, f->locals[k].stale};
}

static void restore_owns(fn *f, const lstate *from, uint32_t count) {
    for (uint32_t k = 0; k < count && k < f->n_locals; ++k) {
        f->locals[k].state = from[k].state;
        f->locals[k].born = from[k].born;
        f->locals[k].stale = from[k].stale;
    }
}

// The locals that existed when block `b` began hold what `as` says, and those made inside it
// hold nothing owned any more. When they agree, when their values were made is merged into both.
static bool same_owns(comp *c, const block *b, lstate *as) {
    fn *f = c->f;
    for (uint32_t k = as ? 0 : b->locals_mark; k < f->n_locals; ++k) {
        if (k < b->locals_mark ? f->locals[k].state != as[k].state : f->locals[k].state == L_OWNS)
            return type_error(c, k < b->locals_mark
                                     ? "an owned value is given on one path and kept on another; every path must do the same"
                                     : "an owned value made in this block is not given before the block ends");
    }
    for (uint32_t k = 0; as && k < b->locals_mark && k < f->n_locals; ++k) {
        local *l = &f->locals[k];
        l->born = as[k].born = merged_born(l->type, l->born, as[k].born);
        l->stale = as[k].stale = l->stale || as[k].stale;
    }
    return true;
}

// The end of one turn of a loop that has a release inside it: a str kept from turn to turn
// must not be made anew in the turn, since the next turn's release was checked against the
// value from before the loop. The head's state is in `out` and `owns_out`, which a loop does
// not use otherwise (`in` has taken in the states of the exits by now).
static bool same_turn(comp *c, const block *b) {
    const fn *f = c->f;
    if (f->releases == b->releases)
        return true;
    for (uint32_t k = 0; k < b->out.depth; ++k) {
        if (bank_of(b->out.types[k]) == BANK_S && f->stack[k].born != b->out.born[k])
            return type_error(c, "a str kept from turn to turn of this loop is made anew after a release in it; "
                                 "the next turn could read bytes the release gave back");
    }
    for (uint32_t k = 0; k < b->locals_mark && k < f->n_locals; ++k) {
        const local *l = &f->locals[k];
        if (bank_of(l->type) == BANK_S && (l->born != b->owns_out[k].born || l->stale != b->owns_out[k].stale))
            return type_error(c, "a str local kept from turn to turn of this loop is made anew after a release in "
                                 "it; the next turn could read bytes the release gave back");
    }
    return true;
}

// A release, or a mark given to a word that may release it: the str values made after mark
// number `serial` are gone. One still on the stack is refused; a local holding one is stale. In a
// defer run because the word fails, the stack below the defer is dropped unread: only the
// defer's own values count (RFC-0035).
static bool released(comp *c, uint8_t serial) {
    fn *f = c->f;
    ++f->releases;
    for (uint32_t k = c->leaving && c->in_defer ? f->floor : 0; k < f->depth; ++k) {
        if (bank_of(f->stack[k].type) == BANK_S && f->stack[k].born >= serial)
            return type_error(c, "a str made after this mark is still on the stack; the release gives its bytes back");
    }
    for (uint32_t k = 0; k < f->n_locals; ++k) {
        if (bank_of(f->locals[k].type) == BANK_S && f->locals[k].born >= serial)
            f->locals[k].stale = true;
    }
    return true;
}

static block *open_block(comp *c, uint8_t kind) {
    fn *f = c->f;
    if (f->n_blocks == MAX_BLOCKS) {
        syntax(c, "blocks are nested too deeply");
        return NULL;
    }
    block *b = f->blocks[f->n_blocks];
    if (!b && !(b = f->blocks[f->n_blocks] = arena_alloc(c, sizeof(block))))
        return NULL;
    __builtin_memset(b, 0, sizeof *b);
    b->depth = (uint8_t)f->n_blocks++;
    b->kind = kind;
    b->exits = b->else_jump = b->next_test = b->nexts = NONE;
    b->locals_mark = f->n_locals;
    b->nloc_mark[0] = f->nloc[0];
    b->nloc_mark[1] = f->nloc[1];
    snapshot(f, &b->in);
    save_owns(f, b->owns_in);
    b->releases = f->releases;
    if (kind == B_LOOP || kind == B_DO) { // the head as it was: `in` takes in what leaves the loop
        b->out = b->in;
        __builtin_memcpy(b->owns_out, b->owns_in, sizeof b->owns_out);
    }
    return b;
}

// Locals made inside a block end with it.
static void close_scope(fn *f, const block *b) {
    while (f->n_defers && f->defers[f->n_defers - 1].block > b->depth)
        --f->n_defers;
    for (uint32_t k = b->locals_mark; k < f->n_locals; ++k) {
        if (f->locals[k].drec != NONE)
            ((dlocal *)f->dlocals.ptr)[f->locals[k].drec].to = f->code.n;
    }
    f->n_locals = b->locals_mark;
    f->nloc[0] = b->nloc_mark[0];
    f->nloc[1] = b->nloc_mark[1];
}

// The condition on top of the stack decides: when it is true the next instruction, a far jump
// to `chain`, is skipped. With `negate` the jump is taken when the condition is true.
static bool branch_unless(comp *c, bool negate, uint32_t *chain) {
    entry e;
    if (!pop_cond(c, &e))
        return false;
    // The jump to `chain` is taken when the condition fails (with `negate`, when it holds). One instruction of two words does it
    // for a compare of the integer banks; the other conditions keep the short jump over a JMP.
    entry jump = e;
    if (!negate)
        cond_negate(&jump);
    // the condition was read from registers at and above its stack position, which stay
    // untouched while the values below are put into theirs
    if (far_form(jump.op))
        return settle_all(c) && cond_jump_far(c, &jump, chain);
    if (negate)
        cond_negate(&e);
    return settle_all(c) && cond_jump(c, &e, 1) && jump_later(c, chain);
}

static bool do_if(comp *c) {
    uint32_t chain = NONE;
    if (!branch_unless(c, false, &chain))
        return false;
    block *b = open_block(c, B_IF);
    if (!b)
        return false;
    b->else_jump = chain;
    return advance(c);
}

static bool do_else(comp *c) {
    fn *f = c->f;
    block *b = f->n_blocks ? f->blocks[f->n_blocks - 1] : NULL;
    if (!b || b->kind != B_IF || b->has_else)
        return syntax(c, "else without an open if");
    if (!f->dead) {
        if (!settle_all(c))
            return false;
        snapshot(f, &b->out);
        save_owns(f, b->owns_out);
        for (uint32_t k = b->locals_mark; k < f->n_locals; ++k) {
            if (f->locals[k].state == L_OWNS)
                return type_error(c, "an owned value made in this block is not given before the block ends");
        }
        b->has_out = true;
        if (!jump_later(c, &b->exits))
            return false;
    }
    land(c, &b->else_jump);
    close_scope(f, b);
    restore(f, &b->in);
    restore_owns(f, b->owns_in, b->locals_mark);
    f->dead = false;
    b->has_else = true;
    return advance(c);
}

static bool end_if(comp *c, block *b) {
    fn *f = c->f;
    if (!f->dead) {
        if (!settle_all(c))
            return false;
        if (b->has_out ? !same_stack(f, &b->out)
                       : !b->has_else && !same_stack(f, &b->in))
            return type_error(c, b->has_else ? "the two branches of this if leave different stacks"
                                             : "an if without else must leave the stack as it found it");
        if (b->has_out ? !same_owns(c, b, b->owns_out) : !b->has_else ? !same_owns(c, b, b->owns_in)
                                                                       : !same_owns(c, b, NULL))
            return false;
    } else if (b->has_out) {
        restore(f, &b->out);
        restore_owns(f, b->owns_out, b->locals_mark);
        f->dead = false;
    } else if (!b->has_else) {
        restore(f, &b->in);
        restore_owns(f, b->owns_in, b->locals_mark);
        f->dead = false;
    }
    land(c, &b->else_jump);
    land(c, &b->exits);
    close_scope(f, b);
    --f->n_blocks;
    return true;
}

// loop [ ( name ) ]
static bool do_loop(comp *c) {
    fn *f = c->f;
    name n = {0};
    if (!advance(c))
        return false;
    if (c->tok.kind == PNX_T_LPAREN)
        return syntax(c, "a loop has no name: break 2 . leaves two loops");
    if (c->tok.kind == PNX_T_LPAREN) {
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_NAME)
            return name_due(c, "a loop name is expected: loop (name)");
        n = tok_name(c);
        if (!name_is_free(c, n) || !advance(c))
            return false;
        if (c->tok.kind != PNX_T_RPAREN)
            return syntax(c, "a loop name is one name in parentheses");
        if (!advance(c))
            return false;
    }
    if (!settle_all(c))
        return false;
    block *b = open_block(c, B_LOOP);
    if (!b)
        return false;
    b->name = n;
    b->head = f->code.n;
    f->def_at = NONE;
    return true;
}

// The loop that while, until or break leaves: the innermost one, or the one named in
// parentheses after the word. The current token is the word itself.
static bool leave_target(comp *c, block **out, pnx_word_id which) {
    fn *f = c->f;
    const pnx_token at = c->tok;
    if (!advance(c))
        return false;
    uint32_t want = 1; // `break 2 .` leaves two loops (RFC-0049)
    if ((which == PNX_KW_break || which == PNX_KW_continue) && c->tok.kind == PNX_T_INT) {
        if (c->tok.integer < 1 || c->tok.integer > 64)
            return error_at(c, PINAX_ERR_SYNTAX, at.line, at.column, "the depth of break and continue is 1 or more");
        want = (uint32_t)c->tok.integer;
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_DOT)
            return syntax(c, "a depth is followed by a period: break 2 .");
    }
    if (which == PNX_KW_break || which == PNX_KW_continue) {
        if (c->tok.kind != PNX_T_DOT)
            return syntax(c, which == PNX_KW_break ? "break ends with a period: break ." : "continue ends with a period: continue .");
        if (!advance(c))
            return false;
    }
    uint32_t seen = 0;
    name n = {0};
    if (c->tok.kind == PNX_T_LPAREN)
        return syntax(c, "a loop has no name: break 2 . leaves two loops");
    if (c->tok.kind == PNX_T_LPAREN) {
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_NAME)
            return name_due(c, "a loop name is expected in the parentheses");
        n = tok_name(c);
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_RPAREN)
            return syntax(c, "a loop name is one name in parentheses");
        if (!advance(c))
            return false;
    }
    for (uint32_t k = f->n_blocks; k-- > 0;) {
        block *b = f->blocks[k];
        if (b->kind == B_IBLOCK) // RFC-0063 L2
            return error_at(c, PINAX_ERR_SYNTAX, at.line, at.column,
                            "a block given to an inline procedure ends at its end or fails: break and continue do not leave it");
        if (b->kind == B_INLINE)
            break; // the body of an inline procedure leaves only its own loops
        if (c->ad_fn == f && k < c->ad_floor) // the block of filter, map, skip_while or head_while gives a value: it leaves no loop (RFC-0050)
            return error_at(c, PINAX_ERR_SYNTAX, at.line, at.column,
                            "the block of filter, map, skip_while or head_while gives a value and leaves no loop: "
                            "break and continue belong to the block of each; drop an element with filter, end the walk with head_while");
        if (b->kind == B_DO) {
            // the block of a combining word that gives nothing is one loop with its stem (RFC-0036)
            const bool leaves = b->use == USE_EACH || b->use == USE_EACH_INDEX || b->use == USE_TIMES;
            if (leaves && !n.length && ++seen == want) {
                *out = b;
                return true;
            }
            if (leaves && !n.length && seen < want)
                continue; // break 2 . across the block of an each: it is one of the levels (RFC-0049)
            return error_at(c, PINAX_ERR_SYNTAX, at.line, at.column,
                            leaves ? "a named loop outside this block is not left from inside it; break leaves the block"
                                   : "only the block of each, each_index or times is left early; this procedure gives a "
                                     "result made from every element");
        }
        if (b->kind == B_LOOP && (n.length ? b->name.length && name_eq(b->name, n) : ++seen == want)) {
            *out = b;
            return true;
        }
    }
    return error_at(c, PINAX_ERR_SYNTAX, at.line, at.column,
                    n.length ? "no loop of this name encloses this place" : "break and continue belong inside a loop");
}

static bool do_leave(comp *c, pnx_word_id which) {
    fn *f = c->f;
    if (which == PNX_KW_while || which == PNX_KW_until)
        return syntax(c, "while and until are gone: write the condition with if: x if break . end");
    const pnx_token at = c->tok;
    // The condition must be taken before the loop name is read, but the name decides which
    // stack it is checked against; so the condition is popped first and kept.
    entry cond = {0};
    if (which != PNX_KW_break && which != PNX_KW_continue && !pop_cond(c, &cond))
        return false;
    block *target;
    if (!leave_target(c, &target, which))
        return false;
    if (which == PNX_KW_while)
        cond_negate(&cond); // leave when the condition is false
    if (!settle_all(c))
        return false;
    { // across the block of a combining word its operands lie between: they are left with it
        const uint32_t depth = f->depth;
        for (uint32_t k = f->n_blocks; k-- > 0;) {
            block *x = f->blocks[k];
            if (x == target)
                break;
            if (x->kind == B_DO)
                f->depth = x->in.depth > x->n_hidden ? x->in.depth - x->n_hidden : 0;
        }
        const bool same = same_stack(f, &target->in);
        f->depth = depth;
        if (!same)
            return error_at(c, PINAX_ERR_TYPE, at.line, at.column,
                            "where a loop is left the stack must be as it was when the loop began");
    }
    const uint32_t from = target->depth + 1;
    if (which == PNX_KW_continue) { // to the next pass: the defers inside the body run on the way
        if (!emit_defers(c, from) || !same_owns(c, target, target->owns_in))
            return false;
        f->dead = true;
        return jump_later(c, &target->nexts);
    }
    target->targeted = true;
    if (defers_from(f, from)) { // the defers inside the loop run on the way out
        lstate states[MAX_LOCALS];
        save_owns(f, states);
        uint32_t stub = NONE, stay = NONE;
        if (which != PNX_KW_break) { // stay: skip the jump out
            cond_negate(&cond);
            if (!cond_jump(c, &cond, 1) || !jump_later(c, &stub) || !jump_later(c, &stay))
                return false;
            land(c, &stub);
        }
        if (!emit_defers(c, from) || !same_owns(c, target, target->owns_in) || !jump_later(c, &target->exits))
            return false;
        restore_owns(f, states, f->n_locals);
        if (which == PNX_KW_break) {
            f->dead = true;
            return true;
        }
        land(c, &stay);
        return true;
    }
    if (!same_owns(c, target, target->owns_in))
        return false;
    if (which == PNX_KW_break) {
        f->dead = true;
        return jump_later(c, &target->exits);
    }
    // skip the far jump unless the loop is to be left
    cond_negate(&cond);
    return cond_jump(c, &cond, 1) && jump_later(c, &target->exits);
}

static bool end_loop(comp *c, block *b) {
    fn *f = c->f;
    if (!f->dead && !emit_defers(c, b->depth + 1)) // the end of one turn leaves the body
        return false;
    if (b->nexts != NONE) { // continue lands here, with the stack the pass began with
        if (f->dead) {
            restore(f, &b->in);
            restore_owns(f, b->owns_in, b->locals_mark);
            f->dead = false;
        }
        land(c, &b->nexts);
    }
    if (!f->dead) {
        if (!settle_all(c))
            return false;
        if (f->depth == b->out.depth && !same_turn(c, b))
            return false;
        if (!same_stack(f, &b->in))
            return type_error(c, "one turn of a loop must leave the stack as it found it");
        if (!same_owns(c, b, b->owns_in))
            return false;
        uint32_t n = f->code.n - b->head + 2;
        if (n > 0xffffu)
            n = 0xffffu;
        if (emit(c, PNX_ABX(PNX_CHECK, 0, n)) == NONE)
            return false;
        f->last_check = f->code.n;
        const uint32_t at = emit(c, 0);
        if (at == NONE)
            return false;
        *code_at(f, at) = PNX_AX(PNX_JMP, (uint32_t)((int32_t)b->head - (int32_t)(at + 1)));
    }
    land(c, &b->exits);
    close_scope(f, b);
    restore(f, &b->in);
    restore_owns(f, b->owns_in, b->locals_mark);
    f->dead = !b->targeted; // a loop nothing leaves never ends (D0022)
    --f->n_blocks;
    return true;
}

// Moves the results into the first registers of the window and returns. The results are the
// values the code can reach; operands of running blocks lie between them and do not count.
static bool emit_return(comp *c) {
    fn *f = c->f;
    if (f->n_defers && !emit_defers(c, 0)) // every block is left
        return false;
    const sig *s = f->sig;
    uint32_t at[MAX_PARAMS], n = 0, count[2] = {0, 0};
    for (uint32_t k = 0; k < f->depth; ++k) {
        if (f->stack[k].hidden)
            continue;
        if (n == s->n_out)
            return type_error(c, "the stack does not hold exactly the results of the signature here");
        if (f->stack[k].type != s->out[n])
            return type_error(c, "a result has another type than the signature says");
        if (s->out_owned[n] ? !give(c, k) : f->stack[k].owned)
            return type_error(c, s->out_owned[n] ? "this result is owned; the value returned is not"
                                                 : "an owned value is returned through a result marked owned");
        ++count[bank_of(s->out[n])];
        at[n++] = k;
    }
    if (n != s->n_out)
        return type_error(c, "the stack does not hold exactly the results of the signature here");
    if (!nothing_owned(c))
        return false;
    // a call in tail position: nothing was emitted since, and its results are the results
    bool tail = f->tail_at != NONE && f->tail_at + 2 == f->code.n && f->tail_depth == f->depth;
    for (uint32_t k = 0; tail && k < n; ++k)
        tail = at[k] == f->depth - n + k && f->stack[at[k]].kind == E_SLOT;
    if (tail) {
        f->lines.n = f->tail_at;
        f->code.n = f->tail_at; // the call is taken back; its arguments move to the front of the window
        for (uint32_t k = 0; k < f->tail_in[0]; ++k) {
            if (emit(c, PNX_ABC(PNX_MOVI, k, f->tail_base[0] + k, 0)) == NONE)
                return false;
        }
        for (uint32_t k = 0; k < f->tail_in[1]; ++k) {
            if (emit(c, PNX_ABC(PNX_MOVS, k, f->tail_base[1] + k, 0)) == NONE)
                return false;
        }
        const uint32_t word = f->tail_word;
        f->tail_at = NONE;
        // the loader wants the budget charged right before a tail call, as before every call
        return check_before_call(c) && emit(c, PNX_ABC(PNX_TCALL, 0, 0, 0)) != NONE && emit(c, word) != NONE;
    }
    // One result of a bank goes straight from where it is. Several are first all put into
    // their stack registers, which lie above the targets, and then moved down in rising order.
    for (uint32_t k = 0; k < n; ++k) {
        if (count[bank_of(f->stack[at[k]].type)] > 1 && !settle(c, at[k]))
            return false;
    }
    uint32_t pos[2] = {0, 0};
    for (uint32_t k = 0; k < n; ++k) {
        entry    *e = &f->stack[at[k]];
        const uint32_t target = pos[bank_of(e->type)]++;
        if (e->kind == E_LOCAL) {
            if (e->reg != target && !move_slot(c, e->type, target, e->reg))
                return false;
        } else if (e->kind == E_CONST) {
            if (!load_int(c, target, e->value))
                return false;
        } else {
            if (!settle(c, at[k]) || !move_slot(c, e->type, target, slot_of(c, at[k])))
                return false;
        }
    }
    f->def_at = NONE;
    return emit(c, PNX_ABC(s->fails ? PNX_RETOK : PNX_RET, 0, 0, 0)) != NONE;
}

static bool end_orelse(comp *c, block *b) {
    fn *f = c->f;
    if (!f->dead) {
        if (!settle_all(c))
            return false;
        if (!same_stack(f, &b->out))
            return type_error(c, "the body of or_else must leave what the procedure would have given, or leave the procedure or the loop");
        if (!same_owns(c, b, b->owns_in))
            return false;
    }
    restore(f, &b->out);
    restore_owns(f, b->owns_in, b->locals_mark);
    f->floor = b->floor_mark;
    f->dead = false;
    land(c, &b->exits);
    close_scope(f, b);
    --f->n_blocks;
    return true;
}

// ---- case ---------------------------------------------------------------------------------

static bool add_string(comp *c, const pnx_token *t, uint32_t *index);

// value case  v of ... end  ( v , v ) of ... end  otherwise ... end  end
static bool do_case(comp *c) {
    fn *f = c->f;
    if (!need(c, 1))
        return false;
    const tid type = f->stack[f->depth - 1].type;
    if (type != TY_INT && type != TY_STR && type != TY_ERR && !is_narrow(type)) // a narrow integer too (RFC-0025)
        return type_error(c, "case compares an int, a narrow integer, an err or a str");
    if (!settle(c, f->depth - 1))
        return false;
    const uint32_t subject = slot_of(c, f->depth - 1);
    --f->depth;
    if (!settle_all(c))
        return false;
    block *b = open_block(c, B_CASE);
    if (!b)
        return false;
    b->subject = (uint8_t)subject;
    b->subject_type = type;
    return advance(c);
}

static bool err_constant(name n, int64_t *value);
static const constant *module_const(comp *c, name path);

// One value of a case branch; the current token is the value.
static bool case_value(comp *c, block *b, int64_t *value) {
    tid type = TY_NONE;
    const name n = tok_name(c);
    switch (c->tok.kind) {
    case PNX_T_INT:
    case PNX_T_CHAR:
        type = c->tok.kind == PNX_T_CHAR ? char_type(c, &c->tok) : TY_INT;
        *value = c->tok.integer;
        break;
    case PNX_T_STRING:
    case PNX_T_RAW:
    case PNX_T_TEXT: {
        uint32_t index;
        if (!add_string(c, &c->tok, &index))
            return false;
        type = TY_STR;
        *value = index;
        break;
    }
    case PNX_T_NAME: {
        const constant *k = find_const(c, n);
        if (!k)
            return type_error(c, "a case value is a literal or the name of a const");
        type = k->type;
        *value = k->value;
        break;
    }
    case PNX_T_PATH: {
        if (n.length > 4 && __builtin_memcmp(n.text, "err.", 4) == 0 &&
            err_constant((name){n.text + 4, n.length - 4}, value)) {
            type = TY_ERR;
            break;
        }
        const constant *k = module_const(c, n); // a const or a failure code a module exports (RFC-0037)
        if (!k || k->type == TY_STR)
            return type_error(c, "a case value is a literal or the name of a const");
        type = k->type;
        *value = k->value;
        break;
    }
    default: return syntax(c, "a case value is expected here");
    }
    if (!item_narrow(c, &type, *value, b->subject_type))
        return false;
    if (type != b->subject_type)
        return type_error(c, "a case value has another type than the value compared");
    for (uint32_t k = 0; k < b->n_values; ++k) {
        bool same = b->values[k] == *value;
        if (type == TY_STR && !same) {
            const uint8_t   *xb, *yb;
            const pnx_sconst x = sconst_at(c, (uint32_t)b->values[k], &xb), y = sconst_at(c, (uint32_t)*value, &yb);
            same = x.length == y.length && __builtin_memcmp(xb, yb, x.length) == 0;
        }
        if (same)
            return type_error(c, "this value is already in an earlier branch of the case");
    }
    if (b->n_values == MAX_CASE)
        return syntax(c, "a case has at most 32 values");
    b->values[b->n_values++] = *value;
    return advance(c);
}

// Emits the test of one value. The last test of a branch jumps to the next branch when it
// does not match; the earlier ones jump into the body when they do.
static bool case_test(comp *c, block *b, int64_t value, bool last, uint32_t *body) {
    const uint32_t subject = b->subject;
    if (b->subject_type == TY_STR) {
        const uint32_t scratch = top_slot(c, BANK_S, 2) + 1; // the subject's own register is the top one
        if (emit(c, PNX_ABX(PNX_LOADKS, scratch, (uint32_t)value)) == NONE ||
            emit(c, PNX_ABC(last ? PNX_JSEQ : PNX_JSNE, subject, scratch, 1)) == NONE)
            return false;
    } else if (fits8(value)) {
        if (emit(c, PNX_ABC(last ? PNX_JEQI : PNX_JNEI, subject, (uint8_t)(int8_t)value, 1)) == NONE)
            return false;
    } else {
        const uint32_t scratch = top_slot(c, BANK_I, 2) + 1;
        if (!load_int(c, scratch, value) || emit(c, PNX_ABC(last ? PNX_JEQ : PNX_JNE, subject, scratch, 1)) == NONE)
            return false;
    }
    return jump_later(c, last ? &b->next_test : body);
}

// A token directly inside case ... end: the values of a branch, otherwise, or the end.
static bool case_item(comp *c) {
    fn *f = c->f;
    block *b = f->blocks[f->n_blocks - 1];
    if (is_word(c, PNX_KW_end)) {
        land(c, &b->next_test);
        if (!b->has_otherwise && emit(c, PNX_ABX(PNX_FAULT, 0, PINAX_ERR_RANGE)) == NONE)
            return false; // no branch matched: a fault (RFC-0008 section 5.7)
        if (b->has_out) {
            restore(f, &b->out);
            restore_owns(f, b->owns_out, b->locals_mark);
            f->dead = false;
        } else {
            f->dead = true;
        }
        land(c, &b->exits);
        --f->n_blocks;
        return advance(c);
    }
    if (b->has_otherwise)
        return syntax(c, "otherwise is the last branch of a case");
    if (is_word(c, PNX_KW_otherwise)) {
        land(c, &b->next_test);
        b->has_otherwise = true;
        return open_block(c, B_OF) != NULL && advance(c);
    }
    int64_t  values[MAX_CASE];
    uint32_t count = 0;
    if (is_word(c, PNX_KW_when)) { // when VALUE... do body end (RFC-0049)
        if (!advance(c))
            return false;
        while (!is_word(c, PNX_KW_do)) {
            if (c->tok.kind == PNX_T_END || is_word(c, PNX_KW_end))
                return syntax(c, "the values of a when are followed by do");
            if (count == MAX_CASE)
                return syntax(c, "a match has at most 32 values");
            if (!case_value(c, b, &values[count++]))
                return false;
        }
        if (!count)
            return syntax(c, "when is followed by at least one value");
        land(c, &b->next_test);
        uint32_t body = NONE;
        for (uint32_t k = 0; k < count; ++k) {
            if (!case_test(c, b, values[k], k + 1 == count, &body))
                return false;
        }
        land(c, &body);
        return open_block(c, B_OF) != NULL && advance(c);
    }
    return syntax(c, "a branch of match is when VALUES do ... end");
    if (c->tok.kind == PNX_T_LPAREN) {
        if (!advance(c))
            return false;
        for (;;) {
            if (count == MAX_CASE)
                return syntax(c, "a case has at most 32 values");
            if (!case_value(c, b, &values[count++]))
                return false;
            if (c->tok.kind == PNX_T_RPAREN)
                break;
            if (c->tok.kind != PNX_T_COMMA)
                return syntax(c, "case values are separated by commas");
            if (!advance(c))
                return false;
        }
        if (!advance(c))
            return false;
    } else if (!case_value(c, b, &values[count++])) {
        return false;
    }
    if (!is_word(c, PNX_KW_of))
        return syntax(c, "the values of a case branch are followed by of");
    land(c, &b->next_test);
    uint32_t body = NONE;
    for (uint32_t k = 0; k < count; ++k) {
        if (!case_test(c, b, values[k], k + 1 == count, &body))
            return false;
    }
    land(c, &body);
    return open_block(c, B_OF) != NULL && advance(c);
}

static bool end_of(comp *c, block *b) {
    fn *f = c->f;
    block *parent = f->blocks[b->depth - 1]; // the case this branch belongs to
    if (!f->dead) {
        if (!settle_all(c))
            return false;
        if (parent->has_out) {
            if (!same_stack(f, &parent->out))
                return type_error(c, "the branches of this case leave different stacks");
            if (!same_owns(c, b, parent->owns_out))
                return false;
        } else {
            if (!same_owns(c, b, NULL))
                return false;
            snapshot(f, &parent->out);
            save_owns(f, parent->owns_out);
            parent->has_out = true;
        }
        if (!jump_later(c, &parent->exits))
            return false;
    }
    close_scope(f, b);
    --f->n_blocks;
    restore(f, &parent->in);
    restore_owns(f, parent->owns_in, parent->locals_mark);
    f->dead = false;
    return true;
}

// ---- cat ----------------------------------------------------------------------------------

static bool body_token(comp *c);

// args a b c . : the values the code up to the period leaves (each item of one value). Written right before `cat` they
// are joined into one string and nothing is built in the region but that string; anywhere else they become one args
// value in the region (RFC-0049), which a procedure takes as a parameter `NAME args` and the words of the module args read.
// A cat inside an item is a call inside this one: so many deep at most, or a long source would run the C stack out.
enum { MAX_CATS = 32 };
static bool cat_emit(comp *c, uint32_t first);

// `cat` after an args value that was made elsewhere (a parameter): its values written as args ... . cat writes them
static bool do_cat(comp *c) {
    fn *f = c->f;
    if (f->depth == 0 || f->stack[f->depth - 1].type != TY_ARGS)
        return syntax(c, "cat takes args: args a b . cat, or an args parameter");
    uint32_t ra;
    if (!reg_of(c, f->depth - 1, &ra))
        return false;
    const uint32_t scratch = top_slot(c, BANK_S, 1);
    if (emit(c, PNX_ABC(PNX_RMARK, scratch, 0, 0)) == NONE || emit(c, PNX_ABC(PNX_RCATA, scratch, ra, 0)) == NONE)
        return false;
    --f->depth;
    return push_slot(c, TY_STR) && move_slot(c, TY_STR, slot_of(c, f->depth - 1), scratch) && advance(c);
}

// The values from `first` up to the top of the stack, joined into one string in the region.
static bool cat_emit(comp *c, uint32_t first) {
    fn *f = c->f;
    const uint32_t scratch = top_slot(c, BANK_S, 1);
    if (emit(c, PNX_ABC(PNX_RMARK, scratch, 0, 0)) == NONE)
        return false;
    for (uint32_t k = first; k < f->depth; ++k) {
        const tid type = f->stack[k].type;
        const uint32_t word = type == TY_STR ? PNX_ABC(PNX_RCATS, scratch, slot_of(c, k), 0)
                            : type == TY_BOOL ? PNX_ABC(PNX_RCATB, scratch, slot_of(c, k), 0)
                                              : decimal_op(c, type, slot_of(c, k), scratch);
        if (emit(c, word) == NONE)
            return false;
    }
    f->depth = first;
    return push_slot(c, TY_STR) && move_slot(c, TY_STR, slot_of(c, f->depth - 1), scratch);
}

// The values from `first` up to the top of the stack, put into one args value in the region.
static bool args_emit(comp *c, uint32_t first) {
    fn *f = c->f;
    const uint32_t n = f->depth - first;
    if (n > 64)
        return syntax(c, "an args holds up to 64 values");
    const uint32_t scratch = top_slot(c, BANK_S, 1);
    if (emit(c, PNX_ABC(PNX_RMARK, scratch, 0, 0)) == NONE || emit(c, PNX_ABC(PNX_ARGHEAD, scratch, n, 0)) == NONE)
        return false;
    for (uint32_t k = first; k < f->depth; ++k) {
        const tid type = f->stack[k].type;
        const uint32_t word = type == TY_STR ? PNX_ABC(PNX_ARGPUTS, scratch, slot_of(c, k), 0)
                            : type == TY_BOOL ? PNX_ABC(PNX_ARGPUTI, scratch, slot_of(c, k), 2)
                            : is_dec(type) ? PNX_ABC(PNX_ARGPUTD, scratch, slot_of(c, k), type - TY_DEC)
                            : type == TY_FLOAT ? PNX_ABC(PNX_ARGPUTI, scratch, slot_of(c, k), 5) // its bits; args.k_float
                                           : PNX_ABC(PNX_ARGPUTI, scratch, slot_of(c, k), 1);
        if (emit(c, word) == NONE)
            return false;
    }
    f->depth = first;
    return push_slot(c, TY_ARGS) && move_slot(c, TY_ARGS, slot_of(c, f->depth - 1), scratch);
}

static bool do_args(comp *c) {
    fn *f = c->f;
    if (c->cats == MAX_CATS)
        return syntax(c, "args is nested too deeply");
    if (!advance(c))
        return false;
    ++c->cats;
    const uint32_t first = f->depth, floor = f->floor, blocks = f->n_blocks;
    f->floor = first;
    while (c->tok.kind != PNX_T_DOT) {
        if (c->tok.kind == PNX_T_END)
            return syntax(c, "args is closed by a period: args a b .");
        if (!body_token(c))
            return false;
        if (f->n_blocks < blocks)
            return syntax(c, "this end closes something opened outside the args");
    }
    f->floor = floor;
    --c->cats;
    if (f->n_blocks != blocks)
        return syntax(c, "something opened inside args is not closed");
    if (f->dead || f->depth == first)
        return type_error(c, "args leaves at least one value");
    if (!advance(c)) // past the period
        return false;
    const bool joined = is_word(c, PNX_KW_cat);
    for (uint32_t k = first; k < f->depth; ++k) {
        const tid type = f->stack[k].type;
        if (type == TY_ARGS)
            return type_error(c, "an args holds no args: its values are int, bool, str, dec N and float");
        const bool plain = type == TY_STR || type == TY_BOOL || type == TY_INT || type == TY_FLOAT || is_dec(type);
        if (joined ? (type != TY_STR && type != TY_BOOL && !is_number(c, type)) : !plain)
            return type_error(c, joined ? "cat joins str, int and bool values"
                                        : "an args holds int, bool, str, dec N and float values");
        if (!settle(c, k))
            return false;
    }
    if (joined)
        return cat_emit(c, first) && advance(c);
    return args_emit(c, first);
}
