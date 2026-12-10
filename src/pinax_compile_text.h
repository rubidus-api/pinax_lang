// pinax_compile_text.h - part of the compiler: json and csv, sheet, the text words of json, toml and md.
// Not a header: pinax_compile.c includes it once, in its place, so that it shares that file's
// translation unit and its static names (RFC-0059 Q8, RFC-0063 section 10).

// ---- json and csv (RFC-0009 section 4.5, RFC-0016 S5) -------------------------------------

static bool add_bytes(comp *c, const uint8_t *bytes, uint32_t length, uint32_t *index);

// A text constant into register `reg`.
static bool load_text(comp *c, uint32_t reg, const char *text) {
    uint32_t index;
    return add_bytes(c, (const uint8_t *)text, (uint32_t)__builtin_strlen(text), &index) &&
           emit(c, PNX_ABX(PNX_LOADKS, reg, index)) != NONE;
}
static bool load_name(comp *c, uint32_t reg, name n) {
    uint32_t index;
    return add_bytes(c, n.text, n.length, &index) && emit(c, PNX_ABX(PNX_LOADKS, reg, index)) != NONE;
}

// The registers of a record's text pack and unpack, above the row and the string.
typedef struct textregs {
    uint32_t rr, rs;           // the row; the string read (unpack)
    uint32_t t, aux, ok, size; // I
    uint32_t v, val, key;      // S
} textregs;

// The value text `val` (a JSON token of kind t, or a CSV field) checked against field fd and,
// in the second pass, stored into the row. Every failure joins `bad`.
static bool text_value(comp *c, const textregs *x, const field *fd, uint32_t where, bool json, bool store, uint32_t *bad) {
    if (fd->is_str) {
        if ((json && (emit(c, PNX_ABC(PNX_JEQI, x->t, PNX_JSON_STRING, 1)) == NONE || !jump_later(c, bad))) ||
            emit(c, PNX_ABC(PNX_SLEN, x->aux, x->val, 0)) == NONE || !load_int(c, x->size, fd->extra) ||
            emit(c, PNX_ABC(PNX_JLE, x->aux, x->size, 1)) == NONE || !jump_later(c, bad))
            return false;
        return !store || (emit(c, PNX_ABC(PNX_FSETS, x->val, x->rr, 0)) != NONE && emit(c, where) != NONE);
    }
    if (fd->type == TY_BOOL) { // true, or false; nothing else
        if (json && (emit(c, PNX_ABC(PNX_JEQI, x->t, PNX_JSON_BOOLEAN, 1)) == NONE || !jump_later(c, bad)))
            return false;
        uint32_t done = NONE;
        if (emit(c, PNX_ABX(PNX_LOADI, x->aux, 1)) == NONE || !load_text(c, x->key, "true") ||
            emit(c, PNX_ABC(PNX_JSNE, x->val, x->key, 1)) == NONE || !jump_later(c, &done) ||
            emit(c, PNX_ABX(PNX_LOADI, x->aux, 0)) == NONE || !load_text(c, x->key, "false") ||
            emit(c, PNX_ABC(PNX_JSEQ, x->val, x->key, 1)) == NONE || !jump_later(c, bad))
            return false;
        land(c, &done);
    } else if (is_dec(fd->type)) { // a decimal with no more digits after the point than the field has
        if ((json && (emit(c, PNX_ABC(PNX_JEQI, x->t, PNX_JSON_NUMBER, 1)) == NONE || !jump_later(c, bad))) ||
            emit(c, PNX_ABC(PNX_STODEC, x->aux, x->val, fd->type - TY_DEC)) == NONE || !jump_later(c, bad))
            return false;
    } else if (fd->type == TY_FLOAT) { // any number, rounded to the nearest double; CSV also nan, inf, -inf (D0113)
        if ((json && (emit(c, PNX_ABC(PNX_JEQI, x->t, PNX_JSON_NUMBER, 1)) == NONE || !jump_later(c, bad))) ||
            emit(c, PNX_ABC(PNX_STODEC, x->aux, x->val, PNX_DEC_FLOAT)) == NONE || !jump_later(c, bad))
            return false;
    } else { // a number: an int that fits the field
        if ((json && (emit(c, PNX_ABC(PNX_JEQI, x->t, PNX_JSON_NUMBER, 1)) == NONE || !jump_later(c, bad))) ||
            emit(c, PNX_ABC(PNX_TOINT, x->aux, x->val, 0)) == NONE || !jump_later(c, bad) ||
            emit(c, PNX_ABC(PNX_FITW, x->aux, 0, fd->extra)) == NONE || !jump_later(c, bad))
            return false;
    }
    return !store || (emit(c, PNX_ABC(PNX_FSET, x->aux, x->rr, 0)) != NONE && emit(c, where) != NONE);
}

// row buf json.pack | csv.pack (or fail): the fields as an object (names as keys) or as one
// line, appended; when the buffer is full it is cut back to what it held. s row json.unpack |
// csv.unpack (gives rest str or fail): the fields read into the row (JSON: by name, other keys
// passed over; CSV: in order, the record ending with the last), nothing written unless all are
// right (format otherwise); gives what follows.
static bool text_record(comp *c, bool json, bool unpack) {
    fn *f = c->f;
    const globalsym *g = NULL;
    uint32_t         gi = 0;
    if (!unpack && !need_coll(c, &g, &gi))
        return false;
    if (!need(c, unpack ? 2 : 1))
        return false;
    const tid row = f->stack[f->depth - 1].type;
    const globalsym *table = is_row(row) ? gsym(c, row_global(row)) : NULL;
    if (!table || table->record == NONE || (g && g->kind != GK_BUFFER) || (unpack && f->stack[f->depth - 2].type != TY_STR))
        return type_error(c, unpack ? (json ? "unpack takes a str and a row of a table of records: s row json.unpack"
                                            : "unpack takes a str and a row of a table of records: s row csv.unpack")
                             : json ? "pack takes a row of a table of records and a buffer: row buf json.pack"
                                    : "pack takes a row of a table of records and a buffer: row buf csv.pack");
    if (f->stack[f->depth - 1].owned)
        return type_error(c, "an owned row is kept in a local before its fields are used");
    const record *r = (const record *)c->records.ptr + table->record;
    const uint32_t tab = row_global(row);
    textregs x = {0};
    if (unpack && !settle(c, f->depth - 2))
        return false;
    if (unpack)
        x.rs = slot_of(c, f->depth - 2);
    if (!settle(c, f->depth - 1))
        return false;
    x.rr = slot_of(c, f->depth - 1);
    f->depth -= unpack ? 2 : 1;
    if (!settle_all(c))
        return false;
    const uint32_t ib = top_slot(c, BANK_I, 6) + 1, sb = top_slot(c, BANK_S, 4);
    x.t = ib, x.aux = ib + 1, x.ok = ib + 2, x.size = ib + 3;
    x.v = sb + 1, x.val = sb + 2, x.key = sb + 3;
    uint32_t bad = NONE, over = NONE, nonfinite = NONE;
    if (emit(c, PNX_ABX(PNX_LOADI, x.ok, 1)) == NONE || emit(c, PNX_ABX(PNX_LOADI, x.t, 0)) == NONE)
        return false;
    if (!unpack) {
        const uint32_t start = x.size; // the length before, to cut back to
        if (emit(c, PNX_ABX(PNX_BVIEW, x.v, gi)) == NONE || emit(c, PNX_ABC(PNX_SLEN, start, x.v, 0)) == NONE ||
            (json && (emit_g(c, PNX_JPUTI, x.t, PNX_JSON_OBJECT, gi) == NONE || !jump_later(c, &bad))))
            return false;
        for (uint32_t k = 0; k < r->count; ++k) {
            const field *fd = (const field *)c->fields.ptr + r->first + k;
            const uint32_t where = PNX_FIELD(tab, fd->offset, fd->extra);
            if (json && (!load_name(c, x.key, fd->name) || emit_g(c, PNX_JPUTS, x.key, PNX_JSON_KEY, gi) == NONE ||
                         !jump_later(c, &bad)))
                return false;
            if (fd->is_str ? emit(c, PNX_ABC(PNX_FGETS, x.v, x.rr, 0)) == NONE || emit(c, where) == NONE ||
                                 emit_g(c, json ? PNX_JPUTS : PNX_CPUTS, x.v, json ? PNX_JSON_STRING : 0, gi) == NONE
                           : emit(c, PNX_ABC(PNX_FGET, x.t, x.rr, 0)) == NONE || emit(c, where) == NONE ||
                                 // JSON has no NaN and no infinity: such a value fails with range (D0113)
                                 (json && fd->type == TY_FLOAT &&
                                  (emit(c, PNX_ABC(PNX_FLUN, x.aux, x.t, 0)) == NONE || emit(c, PNX_FU_IS_FINITE) == NONE ||
                                   emit(c, PNX_ABC(PNX_JNEI, x.aux, 0, 1)) == NONE || !jump_later(c, &nonfinite))) ||
                                 emit_g(c, json ? PNX_JPUTI : PNX_CPUTI, x.t,
                                        fd->type == TY_BOOL ? (json ? PNX_JSON_BOOLEAN : 1)
                                        : is_dec(fd->type) ? (json ? PNX_JSON_DEC : 3) + (fd->type - TY_DEC)
                                        : fd->type == TY_FLOAT ? (json ? PNX_JSON_DEC : 3) + PNX_DEC_FLOAT
                                                           : (json ? PNX_JSON_NUMBER : 0), gi) == NONE)
                return false;
            if (!jump_later(c, &bad))
                return false;
        }
        if (emit_g(c, json ? PNX_JPUTI : PNX_CPUTI, x.t, json ? PNX_JSON_OBJECT_END : 2, gi) == NONE ||
            !jump_later(c, &bad) || !jump_later(c, &over))
            return false;
        uint32_t decided = NONE;
        if (nonfinite != NONE) { // what was appended is cut back, and the failure is range
            land(c, &nonfinite);
            if (emit(c, PNX_ABX(PNX_BTRUNC, start, gi)) == NONE || emit(c, PNX_ABX(PNX_LOADI, x.ok, 0)) == NONE ||
                emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_RANGE)) == NONE || !jump_later(c, &decided))
                return false;
        }
        land(c, &bad);
        if (emit(c, PNX_ABX(PNX_BTRUNC, start, gi)) == NONE || emit(c, PNX_ABX(PNX_LOADI, x.ok, 0)) == NONE)
            return false;
        land(c, &over);
        f->def_at = NONE;
        if (emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_FULL)) == NONE)
            return false;
        land(c, &decided);
        return emit(c, PNX_ABC(PNX_JNEI, x.ok, 0, 1)) != NONE && guard_op(c, TY_NONE);
    }
    for (int pass = 0; pass < 2; ++pass) { // first everything is checked, then read again and stored
        if (emit(c, PNX_ABC(PNX_MOVS, x.v, x.rs, 0)) == NONE)
            return false;
        if (!json) {
            for (uint32_t k = 0; k < r->count; ++k) {
                const field *fd = (const field *)c->fields.ptr + r->first + k;
                if (emit(c, PNX_ABC(PNX_CNEXT, x.v, x.val, k + 1 == r->count ? 2 : 1)) == NONE || !jump_later(c, &bad) ||
                    !text_value(c, &x, fd, PNX_FIELD(tab, fd->offset, fd->extra), false, pass == 1, &bad))
                    return false;
            }
            continue;
        }
        uint32_t done = NONE;
        if (emit(c, PNX_ABC(PNX_JNEXT, x.t, x.val, x.v)) == NONE || !jump_later(c, &bad) ||
            emit(c, PNX_ABC(PNX_JEQI, x.t, PNX_JSON_OBJECT, 1)) == NONE || !jump_later(c, &bad))
            return false;
        const uint32_t head = f->code.n;
        if (emit(c, PNX_ABC(PNX_JNEXT, x.t, x.val, x.v)) == NONE || !jump_later(c, &bad) ||
            emit(c, PNX_ABC(PNX_JNEI, x.t, PNX_JSON_OBJECT_END, 1)) == NONE || !jump_later(c, &done) ||
            emit(c, PNX_ABC(PNX_JEQI, x.t, PNX_JSON_KEY, 1)) == NONE || !jump_later(c, &bad))
            return false;
        for (uint32_t k = 0; k < r->count; ++k) { // the field of that name
            const field *fd = (const field *)c->fields.ptr + r->first + k;
            uint32_t     other = NONE;
            if (!load_name(c, x.key, fd->name) || emit(c, PNX_ABC(PNX_JSEQ, x.val, x.key, 1)) == NONE ||
                !jump_later(c, &other) || emit(c, PNX_ABC(PNX_JNEXT, x.t, x.val, x.v)) == NONE || !jump_later(c, &bad) ||
                !text_value(c, &x, fd, PNX_FIELD(tab, fd->offset, fd->extra), true, pass == 1, &bad) ||
                !loop_back(c, head, x.t, 0))
                return false;
            land(c, &other);
        }
        if (emit(c, PNX_ABC(PNX_JSKIP, x.v, 0, 0)) == NONE || !jump_later(c, &bad) || !loop_back(c, head, x.t, 0))
            return false; // a key of no field: its value passed over
        land(c, &done);
    }
    if (emit(c, PNX_ABC(PNX_MOVS, x.rs, x.v, 0)) == NONE || !jump_later(c, &over))
        return false;
    land(c, &bad);
    if (emit(c, PNX_ABX(PNX_LOADI, x.ok, 0)) == NONE)
        return false;
    land(c, &over);
    f->def_at = NONE;
    return emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_FORMAT)) != NONE && emit(c, PNX_ABC(PNX_JNEI, x.ok, 0, 1)) != NONE &&
           guard_op(c, TY_STR);
}

// A word of json or csv that writes into a buffer: `kind` for JPUTI/JPUTS/CPUTI/CPUTS; `value`
// the type it takes (TY_NONE: none).
static bool text_put(comp *c, uint32_t op, uint32_t kind, tid value) {
    fn *f = c->f;
    const globalsym *g;
    uint32_t         gi, ra = 0;
    if (!need_coll(c, &g, &gi) || (value != TY_NONE && !need(c, 1)))
        return false;
    if (g->kind != GK_BUFFER || (value != TY_NONE && f->stack[f->depth - 1].type != value))
        return type_error(c, value == TY_NONE ? "this procedure takes a buffer" : "this procedure takes a value and a buffer: v buf json.put_int");
    if (value != TY_NONE) {
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
    }
    if (!settle_all(c))
        return false;
    if (value == TY_NONE) { // the instruction reads A: something written
        ra = top_slot(c, BANK_I, 1);
        if (emit(c, PNX_ABX(PNX_LOADI, ra, 0)) == NONE)
            return false;
    }
    return emit_g(c, op, ra, kind, gi) != NONE && guard_op(c, TY_NONE);
}

static const pnx_txword *txw_find(uint8_t module, name n);
static bool txw_word(comp *c, uint8_t module, name n);

static bool json_word(comp *c, name n) {
    fn *f = c->f;
    const bool at = name_is(n, "items_at") || name_is(n, "members_at");
    if (at || name_is(n, "items") || name_is(n, "members")) { // the rails (RFC-0051)
        const uint32_t k = at ? 2 : 1;
        if (!need(c, k) || f->stack[f->depth - 1].type != TY_STR || (at && f->stack[f->depth - 2].type != TY_STR))
            return type_error(c, at ? "this procedure takes the path and the text: path s json.items_at" : "this procedure takes a str: the JSON text");
        const bool members = name_is(n, "members") || name_is(n, "members_at");
        if (!settle(c, f->depth - 1) || (at && !settle(c, f->depth - 2)))
            return false;
        return push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = members ? STEM_JSON_M : STEM_JSON_I, .a = at}) &&
               advance(c);
    }
    static const struct {
        const char *name;
        int64_t     value;
    } kinds[] = {{"object", PNX_JSON_OBJECT}, {"object_end", PNX_JSON_OBJECT_END}, {"array", PNX_JSON_ARRAY},
                 {"array_end", PNX_JSON_ARRAY_END}, {"key", PNX_JSON_KEY}, {"string", PNX_JSON_STRING},
                 {"number", PNX_JSON_NUMBER}, {"boolean", PNX_JSON_BOOLEAN}, {"null", PNX_JSON_NULL}};
    for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; ++k) { // the kinds json.next gives
        if (name_is(n, kinds[k].name))
            return push(c, (entry){.type = TY_INT, .kind = E_CONST, .value = kinds[k].value}) && advance(c);
    }
    if (name_is(n, "begin_object") || name_is(n, "end_object") || name_is(n, "begin_array") || name_is(n, "end_array") ||
        name_is(n, "put_null"))
        return text_put(c, PNX_JPUTI, name_is(n, "begin_object") ? PNX_JSON_OBJECT : name_is(n, "end_object") ? PNX_JSON_OBJECT_END
                                     : name_is(n, "begin_array") ? PNX_JSON_ARRAY : name_is(n, "end_array") ? PNX_JSON_ARRAY_END
                                                                 : PNX_JSON_NULL, TY_NONE);
    if (name_is(n, "put_int") || name_is(n, "put_bool"))
        return text_put(c, PNX_JPUTI, name_is(n, "put_int") ? PNX_JSON_NUMBER : PNX_JSON_BOOLEAN,
                        name_is(n, "put_int") ? TY_INT : TY_BOOL);
    if (name_is(n, "put_dec")) { // d buf json.put_dec : the number with its digits after the point
        const tid t = f->depth >= 2 ? f->stack[f->depth - 2].type : TY_NONE;
        if (!is_dec(t))
            return type_error(c, "put_dec takes a dec(N) and a buffer: d buf json.put_dec");
        return text_put(c, PNX_JPUTI, PNX_JSON_DEC + (t - TY_DEC), t);
    }
    if (name_is(n, "put_float")) // x buf json.put_float : the shortest text; a NaN or an infinity fails with range (D0113)
        return text_put(c, PNX_JPUTI, PNX_JSON_DEC + PNX_DEC_FLOAT, TY_FLOAT);
    if (name_is(n, "put_key") || name_is(n, "put_str"))
        return text_put(c, PNX_JPUTS, name_is(n, "put_key") ? PNX_JSON_KEY : PNX_JSON_STRING, TY_STR);
    if (name_is(n, "pack") || name_is(n, "unpack"))
        return text_record(c, true, name_is(n, "unpack"));
    if (txw_find(8, n))
        return txw_word(c, 8, n);
    if (!name_is(n, "next") && !name_is(n, "skip"))
        return error(c, PINAX_ERR_NOT_FOUND, "the module has no procedure of this name");
    if (!need(c, 1))
        return false;
    if (f->stack[f->depth - 1].type != TY_STR)
        return type_error(c, "this procedure takes the JSON text as a str");
    if (!settle(c, f->depth - 1))
        return false;
    const uint32_t rs = slot_of(c, f->depth - 1);
    --f->depth;
    if (!settle_all(c))
        return false;
    f->def_at = NONE;
    if (name_is(n, "skip")) // (s gives rest str or fail)
        return emit(c, PNX_ABC(PNX_JSKIP, rs, 0, 0)) != NONE && guard_op(c, TY_STR);
    // (s gives kind int, value str, rest str or fail): the value where s was, the rest above
    const uint32_t value = top_slot(c, BANK_S, 2);
    if (emit(c, PNX_ABC(PNX_MOVS, value + 1, rs, 0)) == NONE ||
        emit(c, PNX_ABC(PNX_JNEXT, top_slot(c, BANK_I, 1), value, value + 1)) == NONE || !advance(c))
        return false;
    sig three = {.n_out = 3, .fails = true};
    three.out[0] = TY_INT;
    three.out[1] = three.out[2] = TY_STR;
    const uint32_t zero[2] = {0, 0};
    return guard(c, &three, zero, zero, false);
}

static bool csv_word(comp *c, name n) {
    fn *f = c->f;
    if (name_is(n, "put"))
        return text_put(c, PNX_CPUTS, 0, TY_STR);
    if (name_is(n, "put_int") || name_is(n, "put_bool"))
        return text_put(c, PNX_CPUTI, name_is(n, "put_int") ? 0 : 1, name_is(n, "put_int") ? TY_INT : TY_BOOL);
    if (name_is(n, "put_dec")) {
        const tid t = c->f->depth >= 2 ? c->f->stack[c->f->depth - 2].type : TY_NONE;
        if (!is_dec(t))
            return type_error(c, "put_dec takes a dec(N) and a buffer: d buf csv.put_dec");
        return text_put(c, PNX_CPUTI, 3 + (t - TY_DEC), t);
    }
    if (name_is(n, "put_float")) // x buf csv.put_float : the shortest text, nan, inf, -inf
        return text_put(c, PNX_CPUTI, 3 + PNX_DEC_FLOAT, TY_FLOAT);
    if (name_is(n, "end_line"))
        return text_put(c, PNX_CPUTI, 2, TY_NONE);
    if (name_is(n, "pack") || name_is(n, "unpack"))
        return text_record(c, false, name_is(n, "unpack"));
    if (!name_is(n, "fields"))
        return error(c, PINAX_ERR_NOT_FOUND, "the module has no procedure of this name");
    if (!need(c, 1))
        return false;
    if (f->stack[f->depth - 1].type != TY_STR)
        return type_error(c, "fields takes a line of CSV as a str");
    return settle(c, f->depth - 1) && push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = STEM_CSV}) && advance(c);
}

// ---- sheet (RFC-0042) ---------------------------------------------------------------------

static const pnx_shword *sheet_find(name n) {
    for (uint32_t k = 0; k < PNX_SHW_COUNT; ++k) {
        if (name_is(n, pnx_shwords[k].name))
            return &pnx_shwords[k];
    }
    return NULL;
}
static bool sheet_const(name n, int64_t *value) {
    static const struct {
        const char *name;
        int64_t     value;
    } consts[] = {{"eq", 0},      {"ne", 1},     {"lt", 2},     {"le", 3},      {"gt", 4},       {"ge", 5},
                  {"k_empty", 0}, {"k_int", 1},  {"k_bool", 2}, {"k_dec", 3},   {"k_str", 4}, {"k_date", 5}, {"k_float", 6}};
    for (size_t k = 0; k < sizeof consts / sizeof consts[0]; ++k) {
        if (name_is(n, consts[k].name)) {
            *value = consts[k].value;
            return true;
        }
    }
    return false;
}

static bool sheet_word(comp *c, name n) {
    fn *f = c->f;
    int64_t constant;
    if (sheet_const(n, &constant))
        return push(c, (entry){.type = TY_INT, .kind = E_CONST, .value = constant}) && advance(c);
    const pnx_shword *sw = sheet_find(n);
    if (!sw)
        return error(c, PINAX_ERR_NOT_FOUND, "the module has no procedure of this name");
    const globalsym *g;
    uint32_t         gi;
    if (!need_coll(c, &g, &gi))
        return false;
    if (g->kind != GK_BUFFER)
        return type_error(c, "the procedures of sheet take a buffer last: v row column grid sheet.put_int");
    const bool       two = pnx_shhas(sw->flags, 'O'); // a file and a book: file book sheet.load_csv (RFC-0045)
    const globalsym *g2 = NULL;
    uint32_t         gi2 = 0;
    if (two) {
        if (gi >= REF_GLOBAL)
            return type_error(c, "this procedure of sheet takes a book of its own, not a reference: 0 file book sheet.load_csv");
        if (!need_coll(c, &g2, &gi2))
            return false;
        if (g2->kind != GK_BUFFER)
            return type_error(c, "this procedure of sheet takes the buffer of the file, then the book: 0 file book sheet.load_csv");
    }
    const uint32_t k_in = (uint32_t)pnx_shlen(sw->in);
    if (!need(c, k_in))
        return false;
    uint32_t scale = 0;
    bool     have_scale = false;
    for (uint32_t k = 0; k < k_in; ++k) { // the types, deepest first
        const entry *e = &f->stack[f->depth - k_in + k];
        const char   t = sw->in[k];
        const bool   ok = t == 'i' ? e->type == TY_INT : t == 'b' ? e->type == TY_BOOL : t == 's' ? e->type == TY_STR
                          : t == 'f' ? e->type == TY_FLOAT
                          : t == 'd' ? is_dec(e->type) : (e->type == TY_INT && e->kind == E_CONST && e->value >= 0 && e->value <= 18);
        if (!ok)
            return type_error(c, t == 'n' ? "the digits after the point are a constant 0 to 18: row column 2 grid sheet.dec"
                                          : "this procedure of sheet takes int for row, column and number, str for text, bool for put_bool, dec(N) for put_dec, float for put_float");
        if (t == 'd') {
            scale = e->type - TY_DEC;
            have_scale = true;
        } else if (t == 'n') {
            scale = (uint32_t)e->value;
            have_scale = true;
        }
    }
    for (uint32_t k = 0; k < k_in; ++k) {
        if (!settle(c, f->depth - k_in + k))
            return false;
    }
    f->depth -= k_in;
    if (!settle_all(c))
        return false;
    uint32_t ni, ri;
    bool     si, sr;
    pnx_sheet_regs(sw, &ni, &ri, &si, &sr);
    const uint32_t span = (ni > ri ? ni : ri) ? (ni > ri ? ni : ri) : 1u;
    const uint32_t a = top_slot(c, BANK_I, span + (two ? 1u : 0u));
    const uint32_t b = top_slot(c, BANK_S, 1);
    if (pnx_shhas(sw->in, 'd') && !load_int(c, a + ni - 1, scale))
        return false;
    const bool fails = pnx_shhas(sw->flags, 'F'), ro = pnx_shhas(sw->flags, 'R');
    const uint32_t op = fails ? (ro ? PNX_SHEETRF : PNX_SHEETF) : (ro ? PNX_SHEETR : PNX_SHEET);
    const uint32_t sub = (uint32_t)(sw - pnx_shwords);
    uint32_t       global = gi;
    if (global >= REF_GLOBAL) { // a collection a reference names (RFC-0018)
        if ((!ro && !read_only(c, global)) || !select_ref(c, global - REF_GLOBAL))
            return false;
        global = PNX_GSELECTED;
    }
    if (two) { // the file: a GSEL right before the instruction chooses it; its writes are checked like the book's
        if (!read_only(c, gi2))
            return false;
        if (gi2 >= REF_GLOBAL) {
            if (!select_ref(c, gi2 - REF_GLOBAL))
                return false;
        } else if (!load_int(c, a + span, gi2) || emit_raw(c, PNX_ABC(PNX_GSEL, a + span, PNX_G_BUFFER, 0)) == NONE ||
                   emit_raw(c, 0) == NONE) {
            return false;
        }
    }
    if (emit(c, PNX_ABC(op, a, b, sub)) == NONE || emit(c, global) == NONE)
        return false;
    f->def_at = NONE;
    (void)have_scale;
    const char o = sw->out[0];
    const tid  out = o == 'i' ? TY_INT : o == 'b' ? TY_BOOL : o == 's' ? TY_STR : o == 'f' ? TY_FLOAT : o == 'D' ? (tid)(TY_DEC + scale) : TY_NONE;
    if (fails) {
        sig s = {0};
        if (out != TY_NONE) {
            s.n_out = 1;
            s.out[0] = out;
        }
        s.fails = true;
        const uint32_t base[2] = {0, 0}, in[2] = {0, 0};
        return advance(c) && guard(c, &s, base, in, false);
    }
    return (out == TY_NONE || push_slot(c, out)) && advance(c);
}


// ---- the text words of json, toml and md (RFC-0046) ----------------------------------------------------

static const pnx_txword *txw_find(uint8_t module, name n) {
    for (uint32_t k = 0; k < PNX_TXW_COUNT; ++k) {
        if (pnx_txwords[k].module == module && name_is(n, pnx_txwords[k].name))
            return &pnx_txwords[k];
    }
    return NULL;
}
// the kinds toml.next, toml.at and md.next give
static bool txw_const(uint8_t module, name n, int64_t *value) {
    static const char *const toml[] = {"table", "tables", "string", "int", "float", "bool", "datetime", "array", "inline"};
    static const char *const md[] = {"heading", "paragraph", "code", "quote", "list", "rule", "table"};
    static const char *const args[] = {"k_int", "k_bool", "k_str", "k_dec", "k_float"};
    const char *const *names = module == 11 ? toml : module == 12 ? md : module == 13 ? args : NULL;
    const size_t       count = module == 11 ? sizeof toml / sizeof toml[0] : module == 12 ? sizeof md / sizeof md[0]
                               : module == 13 ? sizeof args / sizeof args[0] : 0;
    for (size_t k = 0; k < count; ++k) {
        if (name_is(n, names[k])) {
            *value = (int64_t)k + 1;
            return true;
        }
    }
    return false;
}

static bool txw_word(comp *c, uint8_t module, name n) {
    fn *f = c->f;
    int64_t constant;
    if (txw_const(module, n, &constant))
        return push(c, (entry){.type = TY_INT, .kind = E_CONST, .value = constant}) && advance(c);
    if ((module == 11 && name_is(n, "items")) || (module == 12 && name_is(n, "blocks"))) { // the rails (RFC-0051)
        if (!need(c, 1) || f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, module == 11 ? "toml.items takes a str: the TOML text" : "md.blocks takes a str: the Markdown text");
        return settle(c, f->depth - 1) &&
               push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = module == 11 ? STEM_TOML : STEM_MD}) && advance(c);
    }
    const pnx_txword *tw = txw_find(module, n);
    if (!tw)
        return error(c, PINAX_ERR_NOT_FOUND, "the module has no procedure of this name");
    const bool       writes = pnx_txhas(tw->flags, 'W'), fails = pnx_txhas(tw->flags, 'F');
    const globalsym *g = NULL;
    uint32_t         gi = 0;
    if (writes) {
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->kind != GK_BUFFER)
            return type_error(c, "this procedure writes into a buffer, which comes last: text buf md.html");
    }
    const uint32_t k_in = (uint32_t)pnx_shlen(tw->in);
    if (!need(c, k_in))
        return false;
    for (uint32_t k = 0; k < k_in; ++k) { // the types, deepest first
        const entry *e = &f->stack[f->depth - k_in + k];
        const char   t = tw->in[k];
        if (t == 'a' ? e->type != TY_ARGS : t == 's' ? e->type != TY_STR : e->type != TY_INT)
            return type_error(c, t == 'a' ? "this procedure takes the number of the value, and then the args: 0 rest args.int"
                                 : t == 's' ? "this procedure takes a str (the text, and the path before it)"
                                            : "this procedure takes an int (the indent, the number of a value, the digits of a dec)");
    }
    tid dec_type = TY_NONE; // args.dec: the scale is a constant, and the value is a dec of it
    if (module == 13 && tw == &pnx_txwords[PNX_TXW_ARGS_DEC]) {
        const entry *n = &f->stack[f->depth - 2];
        if (n->kind != E_CONST || n->value < 0 || n->value > 18)
            return type_error(c, "the digits of args.dec are a constant 0 to 18: 2 rest args.dec");
        dec_type = (tid)(TY_DEC + (uint32_t)n->value);
    }
    for (uint32_t k = 0; k < k_in; ++k) {
        if (!settle(c, f->depth - k_in + k))
            return false;
    }
    f->depth -= k_in;
    if (!settle_all(c))
        return false;
    uint32_t ni, ri, si, so;
    pnx_text_regs(tw, &ni, &ri, &si, &so);
    const uint32_t span_i = ni > ri ? ni : ri, span_s = si > so ? si : so;
    const uint32_t a = top_slot(c, BANK_I, span_i ? span_i : 1);
    const uint32_t b = top_slot(c, BANK_S, span_s ? span_s : 1);
    const uint32_t op = writes ? (fails ? PNX_TXTWF : PNX_TXTW) : (fails ? PNX_TXTF : PNX_TXT);
    const uint32_t sub = (uint32_t)(tw - pnx_txwords);
    uint32_t       global = gi;
    if (writes && global >= REF_GLOBAL) { // a buffer a reference names (RFC-0018)
        if (!read_only(c, global) || !select_ref(c, global - REF_GLOBAL))
            return false;
        global = PNX_GSELECTED;
    } else if (writes && !read_only(c, global)) {
        return false;
    }
    if (emit(c, PNX_ABC(op, a, b, sub)) == NONE || (writes && emit(c, global) == NONE))
        return false;
    f->def_at = NONE;
    sig out = {0};
    for (const char *p = tw->out; *p; ++p)
        out.out[out.n_out++] = *p == 's' ? TY_STR : *p == 'b' ? TY_BOOL : *p == 'f' ? TY_FLOAT : dec_type != TY_NONE ? dec_type : TY_INT;
    if (fails) {
        out.fails = true;
        const uint32_t zero[2] = {0, 0};
        return advance(c) && guard(c, &out, zero, zero, false);
    }
    for (uint32_t k = 0; k < out.n_out; ++k) {
        if (!push_slot(c, out.out[k]))
            return false;
    }
    return advance(c);
}

// The words of the module bytes (RFC-0009 section 4.4): put_T and get_T for T in u8 u16 u32 u64
// i8 i16 i32 i64 (with _be for big-endian, two bytes and more), varint and str (a varint length
// and the bytes). put: (v, buf or fail); get: (s str gives v, rest str or fail).
static bool bytes_word(comp *c, name n) {
    fn *f = c->f;
    static const struct { // the width, and the type the word gives and takes (RFC-0025): i64 and varint are int
        const char *name;
        uint32_t    code;
        tid         type;
    } kinds[] = {{"u8", PNX_W_U8, TY_NARROW + PNX_W_U8},   {"u16", PNX_W_U16, TY_NARROW + PNX_W_U16},
                 {"u32", PNX_W_U32, TY_NARROW + PNX_W_U32}, {"u64", PNX_W_64, TY_NARROW + PNX_W_64},
                 {"i8", PNX_W_I8, TY_NARROW + PNX_W_I8},    {"i16", PNX_W_I16, TY_NARROW + PNX_W_I16},
                 {"i32", PNX_W_I32, TY_NARROW + PNX_W_I32}, {"i64", PNX_W_64, TY_INT},
                 {"varint", PNX_W_VARINT, TY_INT}, {"str", NONE, TY_STR}};
    if (name_is(n, "pack") || name_is(n, "unpack") || name_is(n, "packed_size"))
        return pack_word(c, n);
    const bool put = n.length > 4 && __builtin_memcmp(n.text, "put_", 4) == 0;
    if (!put && !(n.length > 4 && __builtin_memcmp(n.text, "get_", 4) == 0))
        return error(c, PINAX_ERR_NOT_FOUND, "the module has no procedure of this name");
    name rest = {n.text + 4, n.length - 4};
    const bool be = rest.length > 3 && __builtin_memcmp(rest.text + rest.length - 3, "_be", 3) == 0;
    if (be)
        rest.length -= 3;
    uint32_t code = NONE - 1;
    tid      type = TY_INT;
    for (uint32_t k = 0; k < sizeof kinds / sizeof kinds[0]; ++k) {
        if (name_is(rest, kinds[k].name)) {
            code = kinds[k].code;
            type = kinds[k].type;
        }
    }
    if (code == NONE - 1 || (be && (code == NONE || code == PNX_W_VARINT || code == PNX_W_U8 || code == PNX_W_I8)))
        return error(c, PINAX_ERR_NOT_FOUND, "the module has no procedure of this name");
    if (be)
        code |= PNX_W_BE;
    uint32_t ra;
    if (put) { // v buf put_T
        const globalsym *g;
        uint32_t         gi;
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        if (g->kind != GK_BUFFER || f->stack[f->depth - 1].type != type)
            return type_error(c, code == NONE ? "put_str takes a str and a buffer: s buf bytes.put_str"
                                              : "this procedure takes a value of the type its name says and a buffer: n buf bytes.put_u32");
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
        if (!settle_all(c))
            return false;
        return (code == NONE ? emit_g(c, PNX_BPUTS, ra, 1, gi) : emit_g(c, PNX_BPUT, ra, code, gi)) != NONE &&
               guard_op(c, TY_NONE);
    }
    if (!need(c, 1))
        return false;
    if (f->stack[f->depth - 1].type != TY_STR)
        return type_error(c, "this procedure takes a str: s bytes.get_u32");
    if (!settle(c, f->depth - 1))
        return false;
    ra = slot_of(c, f->depth - 1);
    --f->depth;
    if (!settle_all(c))
        return false;
    sig two = {.n_out = 2, .fails = true};
    two.out[0] = type;
    two.out[1] = TY_STR;
    if (code == NONE) { // the value where s was, the rest above it
        const uint32_t value = top_slot(c, BANK_S, 2);
        if (emit(c, PNX_ABC(PNX_MOVS, value + 1, ra, 0)) == NONE ||
            emit(c, PNX_ABC(PNX_SGETS, value, value + 1, 1)) == NONE || !advance(c))
            return false;
    } else if (emit(c, PNX_ABC(PNX_SGET, top_slot(c, BANK_I, 1), ra, code)) == NONE || !advance(c)) {
        return false;
    }
    f->def_at = NONE;
    const uint32_t base[2] = {0, 0}, in[2] = {0, 0};
    return guard(c, &two, base, in, false);
}

static bool push_string(comp *c, uint32_t index);

// Bytes added as a string constant (a program of rex).
static bool add_bytes(comp *c, const uint8_t *bytes, uint32_t length, uint32_t *index) {
    const uint32_t offset = c->base_strbytes + c->strbytes.n;
    for (uint32_t k = 0; k < length; ++k) {
        uint8_t *b = vec_push(c, &c->strbytes, 1);
        if (!b)
            return false;
        *b = bytes[k];
    }
    pnx_sconst *k = vec_push(c, &c->sconst, sizeof(pnx_sconst));
    if (!k)
        return false;
    *k = (pnx_sconst){offset, length};
    if (c->base_sconst + c->sconst.n - 1 > 0xffffu)
        return syntax(c, "too many string constants");
    *index = c->base_sconst + c->sconst.n - 1;
    return true;
}

// The words of rex (RFC-0011 section 4). A regex is a view of a program: rx makes it from a
// constant when the source loads, compile while the script runs.
static bool rex_word(comp *c, uint32_t id) {
    fn *f = c->f;
    uint32_t ra;
    if (id == BW_RX || id == BW_RX_COMPILE) {
        if (!need(c, 1))
            return false;
        const entry pat = f->stack[f->depth - 1];
        if (pat.type != TY_STR)
            return type_error(c, "this procedure takes the pattern as a str");
        if (id == BW_RX_COMPILE) {
            if (!settle(c, f->depth - 1))
                return false;
            ra = slot_of(c, f->depth - 1);
            --f->depth;
            return settle_all(c) && emit(c, PNX_ABC(PNX_XCOMP, top_slot(c, BANK_S, 1), ra, 0)) != NONE &&
                   guard_op(c, TY_REGEX);
        }
        if (!pat.lit)
            return type_error(c, "rx takes a string literal or a const name; a pattern made while running is rex.compile");
        if (!c->rx_buf && !(c->rx_buf = arena_alloc(c, PNX_REX_BUF)))
            return false;
        const uint8_t    *text;
        const pnx_sconst  k = sconst_at(c, pat.lit - 1u, &text);
        const char       *why = NULL;
        uint32_t          at = 0;
        const uint32_t    n = pnx_rex_compile(text, k.length, c->rx_buf,
                                              PNX_REX_BUF, &why, &at);
        if (!n)
            return syntax(c, why ? why : "the pattern makes a program too large");
        uint32_t index;
        if (!add_bytes(c, c->rx_buf, n, &index))
            return false;
        --f->depth; // the text gives way to the program
        if (!push_string(c, index))
            return false;
        f->stack[f->depth - 1].type = TY_REGEX;
        f->stack[f->depth - 1].lit = 0;
        return advance(c);
    }
    const uint32_t args = id == BW_RX_REPLACE ? 3 : id == BW_RX_REPLACE_INTO ? 4 : 2;
    const globalsym *g = NULL;
    uint32_t         gi = 0;
    if (id == BW_RX_REPLACE_INTO && !need_coll(c, &g, &gi))
        return false;
    if (!need(c, 2 + (args > 2)))
        return false;
    const uint32_t first = f->depth - 2 - (args > 2);
    if (f->stack[first].type != TY_STR || f->stack[first + 1].type != TY_REGEX ||
        (args > 2 && f->stack[first + 2].type != TY_STR) || (g && g->kind != GK_BUFFER))
        return type_error(c, args > 2 ? "this procedure takes a str, a regex, the new text (and a buffer): s re new rex.replace"
                                      : "this procedure takes a str and a regex: s re rex.match");
    for (uint32_t k = first; k < f->depth; ++k) {
        if (!settle(c, k))
            return false;
    }
    const uint32_t base = slot_of(c, first);
    (void)slot_of(c, f->depth - 1);
    if (id == BW_RX_MATCHES || id == BW_RX_SPLIT) // a stem over the string and the program
        return push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = id == BW_RX_MATCHES ? STEM_REX : STEM_RSPLIT}) &&
               advance(c);
    f->depth = first;
    if (id == BW_RX_REPLACE) { // the result where s was; the count is not wanted
        if (emit(c, PNX_ABC(PNX_XREPL, top_slot(c, BANK_I, 1), base, base + 1)) == NONE || emit(c, base + 2) == NONE)
            return false;
        f->def_at = NONE;
        return push_slot(c, TY_STR) && advance(c);
    }
    if (!settle_all(c))
        return false;
    f->def_at = NONE;
    if (id == BW_RX_REPLACE_INTO) { // made in the region, then appended; gives the count
        const uint32_t count = top_slot(c, BANK_I, 1);
        return emit(c, PNX_ABC(PNX_XREPL, count, base, base + 1)) != NONE && emit(c, base + 2) != NONE &&
               emit(c, PNX_ABX(PNX_BCAT, base, gi)) != NONE && guard_op(c, TY_INT);
    }
    if (id == BW_RX_MATCH)
        return emit(c, PNX_ABC(PNX_XMATCH, top_slot(c, BANK_S, 1), base, base + 1)) != NONE && guard_op(c, TY_STR);
    if (id == BW_RX_CUT) { // before, match, after: where s and re were, and above
        (void)top_slot(c, BANK_S, 3);
        if (emit(c, PNX_ABC(PNX_XCUT, base, base + 1, base + 2)) == NONE || !advance(c))
            return false;
        sig three = {.n_out = 3, .fails = true};
        three.out[0] = three.out[1] = three.out[2] = TY_STR;
        const uint32_t zero[2] = {0, 0};
        return guard(c, &three, zero, zero, false);
    }
    if (!push_slot(c, TY_BOOL)) // is_match: 0, then 1 when the match is found
        return false;
    const uint32_t r = slot_of(c, f->depth - 1);
    return emit(c, PNX_ABX(PNX_LOADI, r, 0)) != NONE && emit(c, PNX_ABC(PNX_XMATCH, base, base, base + 1)) != NONE &&
           emit(c, PNX_AX(PNX_JMP, 1)) != NONE && emit(c, PNX_ABX(PNX_LOADI, r, 1)) != NONE && advance(c);
}

// The words of ptn that take a pattern (RFC-0009 section 4.3). The pattern is a string
// literal or a const name, checked here; the matcher checks it again when it runs.
static bool ptn_word(comp *c, uint32_t id) {
    fn *f = c->f;
    const uint32_t args = id == BW_PTN_REPLACE ? 3 : 2;
    if (!need(c, args))
        return false;
    for (uint32_t k = 1; k <= args; ++k) {
        if (f->stack[f->depth - k].type != TY_STR)
            return type_error(c, id == BW_PTN_REPLACE ? "replace takes a str, a pattern and the new text: s \"%d+\" \"#\" ptn.replace"
                                                      : "this procedure takes a str and a pattern: s \"%d+\" ptn.match");
    }
    const entry pat = f->stack[f->depth - args + 1];
    if (!pat.lit)
        return type_error(c, "a pattern is a string literal or a const name, so that it is checked at load");
    const uint8_t    *text;
    const pnx_sconst  k = sconst_at(c, pat.lit - 1u, &text);
    const char       *why;
    if (!pnx_ptn_check(text, k.length, &why))
        return syntax(c, why);
    for (uint32_t j = 1; j <= args; ++j) {
        if (!settle(c, f->depth - j))
            return false;
    }
    const uint32_t base = slot_of(c, f->depth - args);
    (void)slot_of(c, f->depth - 1);
    if (id == BW_PTN_MATCHES) // a stem over the string and the pattern
        return push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = STEM_PTN}) && advance(c);
    f->depth -= args;
    if (id == BW_PTN_REPLACE)
        return emit(c, PNX_ABC(PNX_PREPL, base, base, base + 1)) != NONE && emit(c, base + 2) != NONE &&
               push_slot(c, TY_STR) && advance(c);
    if (!settle_all(c))
        return false;
    if (id == BW_PTN_MATCH)
        return emit(c, PNX_ABC(PNX_PMATCH, top_slot(c, BANK_S, 1), base, base + 1)) != NONE && guard_op(c, TY_STR);
    // is_match: 0, then 1 when the match is found (the failure word jumps past it)
    if (!push_slot(c, TY_BOOL))
        return false;
    const uint32_t r = slot_of(c, f->depth - 1);
    f->def_at = NONE;
    return emit(c, PNX_ABX(PNX_LOADI, r, 0)) != NONE && emit(c, PNX_ABC(PNX_PMATCH, base, base, base + 1)) != NONE &&
           emit(c, PNX_AX(PNX_JMP, 1)) != NONE && emit(c, PNX_ABX(PNX_LOADI, r, 1)) != NONE && advance(c);
}

// stem sum
static bool do_sum(comp *c) {
    fn *f = c->f;
    if (f->depth == f->floor || bank_of(f->stack[f->depth - 1].type) != BANK_NONE)
        return type_error(c, "sum takes a rail (for example lo hi range sum)");
    uint8_t  kind, cur, lim, hidden;
    uint16_t src;
    tid     element_type;
    c->ad_ok = true;
    if (!stem_begin(c, &kind, &cur, &lim, &src, &hidden, &element_type))
        return false;
    const tid walk = c->walk_t;
    adapted ad;
    if (kind == STEM_SQL) // it can fail while it is walked, and sum has no failure
        return type_error(c, "a rail that can fail is taken by each: ... end each or_fail");
    if (element_type != TY_INT && element_type != TY_FLOAT && !is_dec(element_type))
        return type_error(c, "sum adds int, dec(N) or float values");
    if (!push_slot(c, element_type)) // a dec(N) sums to a dec(N)
        return false;
    const uint32_t acc = slot_of(c, f->depth - 1);
    uint32_t       exits = NONE, skipped = NONE;
    abset          ab;
    const bool     blocks = c->ab_n > 0; // adapters with a block: the element is held on the stack while they run
    if (blocks) {
        if (!push_slot(c, element_type))
            return false;
        f->stack[f->depth - 1].hidden = true;
    }
    const uint32_t element = blocks ? slot_of(c, f->depth - 1) : top_slot(c, BANK_I, 1);
    uint32_t       fetch   = element; // a map that changes the type: the rail's element is taken into a local of its own
    tid            ended   = walk;
    if (walk != element_type) {
        const local *l = new_local(c, (name){0}, walk);
        if (!l)
            return false;
        fetch = l->reg;
    }
    if (emit(c, PNX_ABX(PNX_LOADI, acc, 0)) == NONE || !settle_all(c) || !ab_init(c, &ab))
        return false;
    const uint32_t head = f->code.n;
    const bool     open = stem_takes(kind); // str.words ... map: the pieces are taken until none is left
    if (open) {
        if (!ab_pre(c, &ab, &exits) || !stem_take(c, kind, fetch, src, cur, lim) || !jump_later(c, &exits))
            return false;
        ad = (adapted){0};
    } else if (emit(c, PNX_ABC(PNX_JLT, cur, lim, 1)) == NONE || !jump_later(c, &exits) || !adapted_cursor(c, cur, &ad)) {
        return false;
    }
    if (kind == STEM_RANGE && !ad.any && !blocks) {
        if (emit(c, PNX_ABC(PNX_ADD, acc, acc, cur)) == NONE)
            return false;
    } else if ((!open && !stem_element(c, kind, fetch, ad.ecur, src)) ||
               (blocks && !ab_run(c, &ab, fetch, &ended, element, element_type, &skipped, &exits)) ||
               (element_type == TY_FLOAT // from the first to the last, each addition rounded once (D0113); 0 is +0.0
                    ? emit(c, PNX_ABC(PNX_FLOP, acc, acc, element)) == NONE || emit(c, PNX_FL_ADD) == NONE
                    : emit(c, PNX_ABC(PNX_ADD, acc, acc, element)) == NONE)) {
        return false;
    }
    land(c, &skipped);
    c->loop_stride = ad.stride;
    if (!loop_back(c, head, cur, open ? 0 : 1))
        return false;
    land(c, &exits);
    f->depth -= (uint32_t)hidden + 1 + blocks;
    return push_slot(c, element_type) && move_slot(c, element_type, slot_of(c, f->depth - 1), acc);
}

// The word after an instruction that can fail. `out` is the type of its one result, TY_NONE
// when it has none; the instruction wrote the result where the stack will hold it.
static bool guard_op(comp *c, tid out) {
    sig s = {0};
    if (out != TY_NONE) {
        s.n_out = 1;
        s.out[0] = out;
    }
    s.fails = true;
    const uint32_t base[2] = {0, 0}, in[2] = {0, 0};
    return advance(c) && guard(c, &s, base, in, false);
}

// The rows of list `gi` move: nothing may keep one, as for truncate.
static bool rows_move(comp *c, uint32_t gi) {
    if (gi >= REF_GLOBAL) { // through a parameter: the callers' lists are looked at
        const local *l = ref_local(c, gi - REF_GLOBAL);
        if (c->f != c->word_fn || !l)
            return type_error(c, "this list is not reachable here");
        ((wordsym *)c->words.ptr + c->def_index)->truncs |= (uint16_t)(1u << (l - c->f->locals));
        return true;
    }
    trunc_site *t = vec_push(c, &c->truncs, sizeof *t);
    if (t)
        *t = (trunc_site){gi, c->tok.line, c->tok.column, NONE, 0};
    return t != NULL;
}

// The module arr (RFC-0060): the middle of a list. One instruction, LMOD.
static bool arr_word(comp *c, uint8_t id) {
    fn *f = c->f;
    const globalsym *g, *from = NULL;
    uint32_t         gi, fi = 0;
    if (id == BW_ARR_COPY && !need_coll(c, &from, &fi)) // to from n dst src arr.copy
        return false;
    if (!need_coll(c, &g, &gi))
        return false;
    if (g->kind != GK_ARRAY && g->kind != GK_LIST)
        return type_error(c, "the procedures of arr take an array or a list");
    if ((id == BW_ARR_INSERT || id == BW_ARR_REMOVE) && g->kind != GK_LIST)
        return type_error(c, "insert_at and remove_at take a list; an array is always full");
    const bool records = g->record != NONE;
    const tid  cell = records ? TY_NONE : num_base(c, g->type);
    uint32_t   flags = g->strcap ? PNX_LM_TEXT : 0, n_in = 0, op = PNX_LM_REV;
    switch (id) {
    case BW_ARR_INSERT:
        op = PNX_LM_INS, n_in = records ? 1 : 2;
        if (!need(c, n_in))
            return false;
        if (f->stack[f->depth - 1].type != TY_INT || (!records && f->stack[f->depth - 2].type != g->type))
            return type_error(c, records ? "insert_at on a list of records takes the place and gives the new row: i rows arr.insert_at or_fail"
                                         : "insert_at takes a value of the list's type and the place: v i xs arr.insert_at or_fail");
        if (!records) {
            const entry *v = &f->stack[f->depth - 2];
            if (v->owned || (v->src && f->locals[v->src - 1].state == L_OWNS))
                return type_error(c, "insert_at can fail and lose an owned row; store it with set, into a field or into a global");
        }
        break;
    case BW_ARR_REMOVE:
        op = PNX_LM_DEL, n_in = 1;
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_INT)
            return type_error(c, "remove_at takes the place and a list: i xs arr.remove_at");
        break;
    case BW_ARR_COPY:
        op = PNX_LM_COPY, n_in = 3;
        if (!need(c, 3))
            return false;
        for (uint32_t k = 1; k <= 3; ++k)
            if (f->stack[f->depth - k].type != TY_INT)
                return type_error(c, "copy takes two places and a count: to from n dst src arr.copy or_fail");
        if ((from->kind != GK_ARRAY && from->kind != GK_LIST) || from->record != g->record || from->strcap != g->strcap ||
            (!records && from->type != g->type))
            return type_error(c, "copy takes two collections of the same cells");
        break;
    case BW_ARR_SEARCH:
        op = PNX_LM_FIND, n_in = 1;
        if (records)
            return type_error(c, "search looks in cells of values; a list of records has none");
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != g->type)
            return type_error(c, "search takes a value of the cells' type: v xs arr.search");
        if (!g->strcap) {
            if (cell == TY_FLOAT)
                flags |= PNX_LM_FLOAT;
            else if (cell != TY_INT && cell != TY_BOOL && !is_narrow(cell))
                return type_error(c, "search looks in cells of int, a narrow integer, dec(N), float, bool or str(N)");
            else if (cell == (tid)(TY_NARROW + PNX_W_64))
                flags |= PNX_LM_U64;
        }
        break;
    default: break;
    }
    if (records && op != PNX_LM_FIND && !rows_move(c, gi))
        return false;
    const tid  out = g->type;
    const bool text = g->strcap != 0;
    for (uint32_t k = f->depth - n_in; k < f->depth; ++k)
        if (!settle(c, k))
            return false;
    uint32_t too_long = NONE;
    if (op == PNX_LM_INS && text) { // a text too long fails with err.range under the guard (RFC-0032), as push
        const uint32_t vs = slot_of(c, f->depth - 2), t = top_slot(c, BANK_I, 2);
        if (emit(c, PNX_ABC(PNX_SLEN, t, vs, 0)) == NONE || emit(c, PNX_ABX(PNX_LOADI, t + 1, g->strcap)) == NONE ||
            emit(c, PNX_ABC(PNX_JLE, t, t + 1, 2)) == NONE || emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_RANGE)) == NONE ||
            !jump_later(c, &too_long))
            return false;
    }
    f->depth -= n_in;
    if (!settle_all(c))
        return false;
    const uint32_t a = top_slot(c, BANK_I, op == PNX_LM_COPY ? 4 : 2), b = top_slot(c, BANK_S, 1);
    uint32_t       x = gi, source = 0;
    if (op == PNX_LM_COPY) {
        if (fi >= REF_GLOBAL) {
            if (emit(c, PNX_ABC(PNX_MOVI, a + 3, fi - REF_GLOBAL, 0)) == NONE)
                return false;
        } else {
            source = fi + 1;
        }
    }
    if (op != PNX_LM_FIND && !read_only(c, gi))
        return false;
    if (gi >= REF_GLOBAL) {
        if (!select_ref(c, gi - REF_GLOBAL))
            return false;
        x = PNX_GSELECTED;
    }
    if (emit(c, PNX_ABC(PNX_LMOD, a, b, op | flags)) == NONE || emit(c, x | source << 16) == NONE)
        return false;
    f->def_at = NONE;
    switch (op) {
    case PNX_LM_INS:
    case PNX_LM_COPY:
        if (emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_FULL)) == NONE || emit(c, PNX_ABC(PNX_JNEI, a + 1, 0, 1)) == NONE)
            return false;
        if (too_long != NONE)
            land(c, &too_long);
        return guard_op(c, records && op == PNX_LM_INS ? out : TY_NONE);
    case PNX_LM_DEL: return (records || push_slot(c, out)) && advance(c);
    case PNX_LM_FIND: return push_slot(c, TY_INT) && push_slot(c, TY_BOOL) && advance(c);
    default: return advance(c);
    }
}

// The words the compiler expands itself. The current token is the word; like a call, this
// ends with the token after the word (and after its guard) current.
// A sort of collection `gi`: the work area must have a cell for each of its cells.
static void sort_seen(comp *c, const globalsym *g, uint32_t gi) {
    if (gi >= REF_GLOBAL)
        c->sort_refs = true;
    else if (g->capacity > c->sort_need)
        c->sort_need = g->capacity;
}

// The work area of the sorts (RFC-0030), at the end of a load: an array of a cell for each cell of
// the largest collection the program sorts. When it sorts one a parameter names, that is any
// array or list. A larger one is added when the program outgrows the one it has.
static bool sort_work(comp *c) {
    uint32_t have = 0, most = 0;
    bool     refs = c->sort_refs;
    for (uint32_t k = 0; k < c->globals.n; ++k) {
        const globalsym *g = (const globalsym *)c->globals.ptr + k;
        if (g->work) {
            have = g->capacity > have ? g->capacity : have;
            refs = refs || g->sorts_refs;
        } else if ((g->kind == GK_ARRAY || g->kind == GK_LIST) && g->capacity > most) {
            most = g->capacity;
        }
    }
    uint32_t need = refs && most > c->sort_need ? most : c->sort_need;
    if (need == 0 && !refs)
        return true;
    need = need ? need : 1; // a parameter sorted, no collection yet: what is declared later counts
    bool refs_kept = false; // a work area says so already
    for (uint32_t k = 0; refs && k < c->globals.n; ++k) {
        const globalsym *g = (const globalsym *)c->globals.ptr + k;
        refs_kept = refs_kept || (g->work && g->sorts_refs);
    }
    if (need <= have && (!refs || refs_kept))
        return true;
    if (c->globals.n >= REF_GLOBAL)
        return type_error(c, "too many globals");
    globalsym *g = vec_push(c, &c->globals, sizeof(globalsym));
    if (!g)
        return false;
    *g = (globalsym){.type = TY_INT, .kind = GK_ARRAY, .work = true, .sorts_refs = refs, .capacity = need > have ? need : have,
                     .record = NONE, .table = NONE, .key = NONE, .module = (uint16_t)c->module};
    return true;
}

// float (RFC-0056): a FLOP or FLUN on the top two or the top value, the result in the place of the first.
static bool float_op(comp *c, bool two, uint32_t sub, tid in, tid out, const char *msg) {
    fn *f = c->f;
    const uint32_t n = two ? 2 : 1;
    if (!need(c, n))
        return false;
    for (uint32_t k = 0; k < n; ++k) {
        if (f->stack[f->depth - 1 - k].type != in)
            return type_error(c, msg);
    }
    const uint32_t dst = slot_of(c, f->depth - n);
    uint32_t       ra, rb = 0;
    if (!reg_of(c, f->depth - n, &ra) || (two && !reg_of(c, f->depth - 1, &rb)))
        return false;
    if (emit_def(c, PNX_ABC(two ? PNX_FLOP : PNX_FLUN, dst, ra, rb), BANK_I) == NONE || emit(c, sub) == NONE)
        return false;
    c->f->def_at = NONE;
    f->depth -= n;
    return push_slot(c, out) && advance(c);
}

// a b eps f.near : a eq b, or |a - b| le eps (a NaN is near nothing; two equal infinities are near)
static bool float_near(comp *c) {
    fn *f = c->f;
    if (!need(c, 3))
        return false;
    for (uint32_t k = 0; k < 3; ++k) {
        if (f->stack[f->depth - 1 - k].type != TY_FLOAT)
            return type_error(c, "f.near takes three float values: a b eps f.near");
        if (!settle(c, f->depth - 1 - k))
            return false;
    }
    const uint32_t ra = slot_of(c, f->depth - 3), rb = slot_of(c, f->depth - 2), re = slot_of(c, f->depth - 1);
    const uint32_t t = top_slot(c, BANK_I, 1); // above the three
    if (emit(c, PNX_ABC(PNX_FLOP, t, ra, rb)) == NONE || emit(c, PNX_FL_EQ) == NONE ||
        emit(c, PNX_ABC(PNX_FLOP, rb, ra, rb)) == NONE || emit(c, PNX_FL_SUB) == NONE ||
        emit(c, PNX_ABC(PNX_FLUN, rb, rb, 0)) == NONE || emit(c, PNX_FU_ABS) == NONE ||
        emit(c, PNX_ABC(PNX_FLOP, rb, rb, re)) == NONE || emit(c, PNX_FL_LE) == NONE ||
        emit(c, PNX_ABC(PNX_OR, ra, t, rb)) == NONE)
        return false;
    c->f->def_at = NONE;
    f->depth -= 3;
    return push_slot(c, TY_BOOL) && advance(c);
}

static bool builtin(comp *c, const struct builtin *w) {
    fn *f = c->f;
    const globalsym *g;
    uint32_t         gi, ra, rb = 0;
    const bool       on_coll = f->depth > f->floor && f->stack[f->depth - 1].type == TY_COLL;
    switch (w->id) {
    case BW_RANGE:
        if (!need(c, 2))
            return false;
        if (f->stack[f->depth - 1].type != TY_INT || f->stack[f->depth - 2].type != TY_INT)
            return type_error(c, "range takes two int values: lo hi range");
        return settle(c, f->depth - 2) && settle(c, f->depth - 1) &&
               push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = STEM_RANGE}) && advance(c);
    case BW_BYTES:
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "bytes takes a str");
        return settle(c, f->depth - 1) && push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = STEM_BYTES}) &&
               advance(c);
    case BW_WORDS:
    case BW_CHARS:
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "this procedure takes a str");
        return settle(c, f->depth - 1) &&
               push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = w->id == BW_CHARS ? STEM_CHARS : STEM_WORDS}) &&
               advance(c);
    case BW_JOIN_INTO:
        return do_join(c);
    case BW_REPLACE_INTO:
        return do_replace_into(c);
    case BW_UPPER:
    case BW_LOWER:
    case BW_IS_UTF8:
    case BW_CHAR_COUNT: { // one str in; a new str in the region, or a bool or a count
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "this procedure takes a str");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        const bool text = w->id == BW_UPPER || w->id == BW_LOWER;
        if (!push_slot(c, text ? TY_STR : w->id == BW_IS_UTF8 ? TY_BOOL : TY_INT))
            return false;
        const uint32_t dst = slot_of(c, f->depth - 1);
        return emit_def(c, text ? PNX_ABC(PNX_RCASE, dst, ra, w->id == BW_LOWER)
                                : PNX_ABC(PNX_SUTF, dst, ra, w->id == BW_CHAR_COUNT),
                        text ? BANK_S : BANK_I) != NONE &&
               advance(c);
    }
    case BW_REPEAT: { // s n repeat : a new str in the region
        if (!need(c, 2))
            return false;
        if (f->stack[f->depth - 2].type != TY_STR || f->stack[f->depth - 1].type != TY_INT)
            return type_error(c, "repeat takes a str and a count: s n str.repeat");
        if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb))
            return false;
        f->depth -= 2;
        if (!push_slot(c, TY_STR))
            return false;
        return emit_def(c, PNX_ABC(PNX_RREP, slot_of(c, f->depth - 1), ra, rb), BANK_S) != NONE && advance(c);
    }
    case BW_TO_INT_BASE: { // s base to_int_base : fails when s is not a number of that base
        if (!need(c, 2))
            return false;
        if (f->stack[f->depth - 2].type != TY_STR || f->stack[f->depth - 1].type != TY_INT)
            return type_error(c, "to_int_base takes a str and a base: s 16 str.to_int_base");
        if (!settle(c, f->depth - 2) || !settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 2);
        rb = slot_of(c, f->depth - 1);
        f->depth -= 2;
        return settle_all(c) && emit(c, PNX_ABC(PNX_TOINTB, top_slot(c, BANK_I, 1), ra, rb)) != NONE &&
               guard_op(c, TY_INT);
    }
    case BW_SPAN: { // s class span : the longest head of bytes of the class, and the rest
        if (!need(c, 2))
            return false;
        const entry class = f->stack[f->depth - 1];
        if (f->stack[f->depth - 2].type != TY_STR || class.type != TY_INT || class.kind != E_CONST ||
            class.value < 1 || class.value > 8)
            return type_error(c, "span takes a str and a class constant: s str.digit str.span");
        --f->depth;
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        f->def_at = NONE;
        return push_slot(c, TY_STR) &&
               emit(c, PNX_ABC(PNX_SSPAN, ra, slot_of(c, f->depth - 1), (uint32_t)class.value)) != NONE && advance(c);
    }
    case BW_RX:
    case BW_RX_COMPILE:
    case BW_RX_IS_MATCH:
    case BW_RX_MATCH:
    case BW_RX_CUT:
    case BW_RX_MATCHES:
    case BW_RX_SPLIT:
    case BW_RX_REPLACE:
    case BW_RX_REPLACE_INTO:
        return rex_word(c, w->id);
    case BW_PTN_IS_MATCH:
    case BW_PTN_MATCH:
    case BW_PTN_MATCHES:
    case BW_PTN_REPLACE:
        return ptn_word(c, w->id);
    case BW_PTN_CAPTURE: { // n capture : capture n of the last match (0: the whole match)
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_INT)
            return type_error(c, "capture takes the number of a capture: 1 ptn.capture");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        if (!push_slot(c, TY_STR))
            return false;
        return emit_def(c, PNX_ABC(PNX_PCAP, slot_of(c, f->depth - 1), ra, 0), BANK_S) != NONE && advance(c);
    }
    case BW_ARR_INSERT:
    case BW_ARR_REMOVE:
    case BW_ARR_REVERSE:
    case BW_ARR_COPY:
    case BW_ARR_SEARCH:
        return arr_word(c, w->id);
    case BW_SORT:
    case BW_SORT_DESC: { // xs sort : the cells in order, in place (RFC-0030)
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->kind != GK_ARRAY && g->kind != GK_LIST)
            return type_error(c, "sort orders the cells of an array or a list");
        if (g->record != NONE)
            return type_error(c, "rows do not move: sort a list of their numbers by a field: order table sort_by record.field");
        uint32_t flags = w->id == BW_SORT_DESC ? PNX_SORT_DESC : 0;
        const tid cell = num_base(c, g->type);
        if (g->strcap)
            flags |= PNX_SORT_STR;
        else if (cell == TY_FLOAT) // the total order of D0113: -0.0 below +0.0, every NaN last
            flags |= PNX_SORT_FLOAT;
        else if (cell != TY_INT && cell != TY_BOOL && !is_narrow(cell))
            return type_error(c, "sort orders cells of int, a narrow integer, dec(N), float, bool or str(N)");
        else if (cell == (tid)(TY_NARROW + PNX_W_64))
            flags |= PNX_SORT_U64;
        sort_seen(c, g, gi);
        return settle_all(c) && emit(c, PNX_ABX(PNX_SORT, flags, gi)) != NONE && advance(c);
    }
    case BW_SORT_BY:
    case BW_SORT_BY_DESC: { // order table sort_by record.field : the row numbers in order of the field
        const globalsym *t;
        uint32_t         ti;
        if (!need_coll(c, &t, &ti) || !need_coll(c, &g, &gi))
            return false;
        // a list of rows of a pool (RFC-0038) too; the rows of a pool itself do not move
        if (t->record == NONE || (t->kind != GK_ARRAY && t->kind != GK_LIST && !(t->kind == GK_POOL && is_row(g->type))) ||
            (g->kind != GK_ARRAY && g->kind != GK_LIST) ||
            g->record != NONE || g->strcap || (base_of(c, g->type) != TY_INT && !is_row(g->type)))
            return type_error(c, "sort_by takes a list of rows or row numbers and a table of records: order table sort_by record.field");
        if (is_row(g->type) && row_global(g->type) != ti) // a list of rows (RFC-0031): of that table
            return type_error(c, "the cells are rows of another table than the one sort_by names");
        if (gi >= REF_GLOBAL && ti >= REF_GLOBAL)
            return type_error(c, "sort_by takes the list or the table from a parameter, not both");
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_PATH)
            return syntax(c, "sort_by is followed by the field: order table sort_by record.field");
        const name path = tok_name(c);
        uint32_t dot = 0;
        while (path.text[dot] != '.')
            ++dot;
        const uint32_t r = find_record_any(c, (name){path.text, dot});
        const field *fd = r == NONE ? NULL : find_field(c, r, (name){path.text + dot + 1, path.length - dot - 1});
        if (!fd)
            return error(c, PINAX_ERR_NOT_FOUND, "the record has no field of this name");
        if (r != t->record)
            return type_error(c, "the field is one of the record the table holds");
        uint32_t flags = w->id == BW_SORT_BY_DESC ? PNX_SORT_DESC : 0;
        const tid key = num_base(c, fd->type);
        if (fd->is_str)
            flags |= PNX_SORT_STR;
        else if (key == TY_FLOAT) // as sort orders floats (D0113)
            flags |= PNX_SORT_FLOAT;
        else if (key != TY_INT && key != TY_BOOL && !is_narrow(key))
            return type_error(c, "sort_by orders by a field of int, a narrow integer, dec(N), float, bool or str(N)");
        else if (key == (tid)(TY_NARROW + PNX_W_64))
            flags |= PNX_SORT_U64;
        if (is_row(g->type))
            flags |= PNX_SORT_ROWS;
        sort_seen(c, g, gi);
        return settle_all(c) && emit(c, PNX_ABX(PNX_SORTBY, flags, gi)) != NONE &&
               emit(c, PNX_FIELD(ti, fd->offset, fd->extra)) != NONE && advance(c);
    }
    case BW_TRUNCATE: { // n c truncate : a buffer or a list cut back to n; more than it holds is a fault
        const pnx_token at = c->tok;
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        if ((g->kind != GK_BUFFER && g->kind != GK_LIST) || f->stack[f->depth - 1].type != TY_INT)
            return type_error(c, "truncate takes a length and a buffer or a list: n c truncate");
        if (g->kind == GK_LIST) { // whether something keeps one of its rows is known when the source is read
            trunc_site *t = vec_push(c, &c->truncs, sizeof *t);
            if (!t)
                return false;
            *t = (trunc_site){gi, at.line, at.column, NONE, 0};
        }
        if (gi >= REF_GLOBAL) { // through a parameter: the word truncates that parameter
            const local *l = ref_local(c, gi - REF_GLOBAL);
            if (c->f != c->word_fn || !l)
                return type_error(c, "this list is not reachable here");
            ((wordsym *)c->words.ptr + c->def_index)->truncs |= (uint16_t)(1u << (l - c->f->locals));
            --c->truncs.n; // not a site of its own: the callers' lists are
        }
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        return emit(c, PNX_ABX(PNX_BTRUNC, ra, gi)) != NONE && advance(c);
    }
    case BW_CRC32:
    case BW_FNV1A:
    case BW_HASH64: { // s crc32 : the hash of the bytes, as an int
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "this procedure takes a str");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        if (!push_slot(c, (tid)(TY_NARROW + (w->id == BW_CRC32 ? PNX_W_U32 : PNX_W_64)))) // u32, u64 (RFC-0025)
            return false;
        const uint32_t kind = w->id == BW_CRC32 ? PNX_HASH_CRC32 : w->id == BW_FNV1A ? PNX_HASH_FNV1A : PNX_HASH_SIP;
        return emit_def(c, PNX_ABC(PNX_SHASH, slot_of(c, f->depth - 1), ra, kind), BANK_I) != NONE && advance(c);
    }
    case BW_BASE64_ENCODE:
    case BW_BASE64_DECODE:
    case BW_HEX_ENCODE:
    case BW_HEX_DECODE:
    case BW_URL_ENCODE:
    case BW_URL_DECODE: { // s buf base64_encode : appended to the buffer; fails with full or format
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        if (g->kind != GK_BUFFER || f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "this procedure takes a str and a buffer, as: s buf encode.base64_encode");
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
        if (!settle_all(c))
            return false;
        const uint32_t kind = (uint32_t)(w->id - BW_BASE64_ENCODE); // in the order of PNX_ENC_...
        return emit_g(c, PNX_BENC, ra, kind, gi) != NONE && guard_op(c, TY_NONE);
    }
    case BW_APPEND_HEX: { // n buf append_hex : fails when the buffer is full
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        if (g->kind != GK_BUFFER || (f->stack[f->depth - 1].type != TY_INT && narrow_width(c, f->stack[f->depth - 1].type) == NONE))
            return type_error(c, "append_hex takes an int or a narrow integer and a buffer: n buf fmt.append_hex");
        if (!pattern_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        if (!settle_all(c))
            return false;
        const uint32_t scratch = top_slot(c, BANK_S, 2) + 1;
        return emit(c, PNX_ABC(PNX_RMARK, scratch, 0, 0)) != NONE && emit(c, PNX_ABC(PNX_RCATX, scratch, ra, 0)) != NONE &&
               emit(c, PNX_ABX(PNX_BCAT, scratch, gi)) != NONE && guard_op(c, TY_NONE);
    }
    case BW_ERR_TEXT: {
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_ERR)
            return type_error(c, "err_text takes an error number");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        if (!push_slot(c, TY_STR))
            return false;
        return emit_def(c, PNX_ABC(PNX_ERRTEXT, slot_of(c, f->depth - 1), ra, 0), BANK_S) != NONE && advance(c);
    }
    case BW_SUM: return do_sum(c) && advance(c);
    case BW_MINIMUM:
    case BW_MAXIMUM: return do_extreme(c, w->id == BW_MAXIMUM);
    case BW_CALL: { // args block call : calls the word the block value names
        if (!need(c, 1))
            return false;
        const tid type = f->stack[f->depth - 1].type;
        if (!is_block(type))
            return type_error(c, "call takes a block value: args f call");
        const sig bs = *((const sig *)c->btypes.ptr + (type - TY_BLOCK));
        if (!settle(c, f->depth - 1))
            return false;
        uint32_t which = slot_of(c, f->depth - 1), moved = 0;
        for (uint32_t k = 0; k < bs.n_in; ++k) // a collection takes a register only as an argument: what is above it moves up
            moved += bs.in[k] == TY_BUF || is_ref(bs.in[k]);
        if (moved) { // and would be written over the value
            if (emit(c, PNX_ABC(PNX_MOVI, which + moved, which, 0)) == NONE)
                return false;
            (void)top_slot(c, BANK_I, moved + 1);
            which += moved;
        }
        --f->depth;
        // what a value names is not known here: a list or an array of records given to it counts as truncated (RFC-0062, Q3, Q5)
        for (uint32_t k = 0; k < bs.n_in && f->depth - f->floor >= bs.n_in; ++k) {
            const entry e = f->stack[f->depth - bs.n_in + k];
            if (!is_ref(bs.in[k]) || e.type != TY_COLL)
                continue;
            const globalsym *list = gsym(c, (uint32_t)e.value);
            if ((list->kind != GK_LIST && list->kind != GK_ARRAY) || list->record == NONE)
                continue;
            if (e.value < REF_GLOBAL) {
                trunc_site *t = vec_push(c, &c->truncs, sizeof *t);
                if (!t)
                    return false;
                *t = (trunc_site){(uint32_t)e.value, c->tok.line, c->tok.column, NONE, 1};
            } else if (f == c->word_fn && ref_local(c, (uint32_t)e.value - REF_GLOBAL)) { // the callers' lists are looked at
                ((wordsym *)c->words.ptr + c->def_index)->truncs |=
                    (uint16_t)(1u << (ref_local(c, (uint32_t)e.value - REF_GLOBAL) - f->locals));
            }
        }
        uint32_t base[2], in[2], out[2];
        if (!call_args(c, &bs, base, false) || (bs.fails && !settle_all(c)))
            return false;
        count_sig(&bs, in, out);
        (void)top_slot(c, BANK_I, (in[0] > out[0] ? in[0] : out[0]) + 1);
        (void)top_slot(c, BANK_S, in[1] > out[1] ? in[1] : out[1]);
        const uint32_t expect = in[0] | in[1] << 8 | out[0] << 16 | out[1] << 24 | (bs.fails ? 0x80000000u : 0);
        if (!check_before_call(c) || emit(c, PNX_ABC(PNX_CALLR, base[BANK_I], base[BANK_S], which)) == NONE ||
            emit(c, expect) == NONE || !advance(c))
            return false;
        return bs.fails ? guard(c, &bs, base, in, false) : push_results(c, &bs, base, in, false);
    }
    case BW_MARK: // the top of the region now; release gives back everything made after it
        if (f->marks == UINT8_MAX)
            return syntax(c, "a procedure makes at most 255 marks");
        ++f->marks;
        if (!push_slot(c, TY_MARK))
            return false;
        f->stack[f->depth - 1].owned = true;
        return emit(c, PNX_ABX(PNX_RTOP, slot_of(c, f->depth - 1), 0)) != NONE && advance(c);
    case BW_RELEASE:
        c->sink = true;
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_MARK)
            return type_error(c, "release takes the mark that mark gave");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        if (!give(c, f->depth - 1))
            return type_error(c, "this mark was already released");
        --f->depth;
        return released(c, f->stack[f->depth].born) && emit(c, PNX_ABX(PNX_RCUT, ra, 0)) != NONE && advance(c);
    case BW_REGION_FREE:
        if (!push_slot(c, TY_INT))
            return false;
        return emit_def(c, PNX_ABX(PNX_RFREE, slot_of(c, f->depth - 1), 0), BANK_I) != NONE && advance(c);
    case BW_LINES:
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "lines takes a str");
        return settle(c, f->depth - 1) && push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = STEM_LINES}) &&
               advance(c);
    case BW_SPLIT: { // s sep split : sep is a str, or one byte written as a character
        if (!need(c, 2))
            return false;
        const entry sep = f->stack[f->depth - 1];
        if (f->stack[f->depth - 2].type != TY_STR)
            return type_error(c, "split takes a str and a separator: s sep split");
        if (sep.type == (tid)(TY_NARROW + PNX_W_U8)) { // a byte (RFC-0025): a character literal, or a u8 constant
            if (sep.kind != E_CONST)
                return type_error(c, "a separator given as a byte is a constant: a character literal (',')");
            --f->depth;
            return settle(c, f->depth - 1) &&
                   push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = STEM_SPLIT_BYTE, .value = sep.value}) &&
                   advance(c);
        }
        if (sep.type != TY_STR)
            return type_error(c, "split takes a str and a separator: s sep split");
        return settle(c, f->depth - 2) && settle(c, f->depth - 1) &&
               push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = STEM_SPLIT}) && advance(c);
    }
    case BW_TRIM:
    case BW_TRIM_LEFT:
    case BW_TRIM_RIGHT: {
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "this procedure takes a str");
        const uint32_t dst = slot_of(c, f->depth - 1);
        if (!reg_of(c, f->depth - 1, &ra) ||
            emit_def(c, PNX_ABC(PNX_STRIM, dst, ra, w->id == BW_TRIM ? 3 : w->id == BW_TRIM_LEFT ? 1 : 2), BANK_S) == NONE)
            return false;
        f->stack[f->depth - 1].kind = E_SLOT;
        f->stack[f->depth - 1].src = 0;
        return advance(c);
    }
    case BW_SLICE: { // s start n slice : a view; outside the string is a fault
        if (!need(c, 3))
            return false;
        if (f->stack[f->depth - 3].type != TY_STR || f->stack[f->depth - 2].type != TY_INT ||
            f->stack[f->depth - 1].type != TY_INT)
            return type_error(c, "slice takes a str, a start and a count: s start n slice");
        uint32_t rs, start, count;
        if (!settle(c, f->depth - 3) || !reg_of(c, f->depth - 2, &start) || !reg_of(c, f->depth - 1, &count))
            return false;
        rs = slot_of(c, f->depth - 3);
        const uint32_t end = top_slot(c, BANK_I, 2), len = end + 1;
        if (emit(c, PNX_ABC(PNX_ADD, end, start, count)) == NONE || emit(c, PNX_ABC(PNX_SLEN, len, rs, 0)) == NONE ||
            emit(c, PNX_ABC(PNX_JLE, end, len, 1)) == NONE || emit(c, PNX_ABX(PNX_FAULT, 0, PINAX_ERR_RANGE)) == NONE ||
            emit(c, PNX_ABC(PNX_SSKIP, rs, rs, start)) == NONE || emit(c, PNX_ABC(PNX_STAKE, rs, rs, count)) == NONE)
            return false;
        f->depth -= 2;
        f->def_at = NONE;
        return advance(c);
    }
    case BW_CUT:
    case BW_TRY_CUT: { // s sep cut : the parts before and after the first sep
        if (!need(c, 2))
            return false;
        if (w->id == BW_CUT && f->stack[f->depth - 2].type == TY_STR && f->stack[f->depth - 1].type == (tid)(TY_NARROW + PNX_W_U8) &&
            f->stack[f->depth - 1].kind == E_CONST && f->stack[f->depth - 1].value >= 0 &&
            f->stack[f->depth - 1].value <= 255) { // the separator is one byte, written as a character
            const uint32_t byte = (uint32_t)f->stack[f->depth - 1].value;
            --f->depth;
            if (!settle(c, f->depth - 1))
                return false;
            ra = slot_of(c, f->depth - 1);
            f->def_at = NONE;
            return push_slot(c, TY_STR) && emit(c, PNX_ABC(PNX_SCUT, ra, slot_of(c, f->depth - 1), byte)) != NONE &&
                   advance(c);
        }
        if (f->stack[f->depth - 2].type != TY_STR || f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "this procedure takes two str values: s sep cut");
        if (!settle(c, f->depth - 2) || !settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 2);
        rb = slot_of(c, f->depth - 1);
        f->def_at = NONE;
        if (w->id == BW_CUT)
            return emit(c, PNX_ABC(PNX_SCUTS, ra, rb, 0)) != NONE && advance(c);
        f->depth -= 2; // the two results come back to the same two registers
        if (!settle_all(c) || emit(c, PNX_ABC(PNX_SCUTSF, ra, rb, 0)) == NONE || !advance(c))
            return false;
        sig two = {.n_out = 2, .fails = true};
        two.out[0] = two.out[1] = TY_STR;
        const uint32_t base[2] = {0, 0}, in[2] = {0, 0};
        return guard(c, &two, base, in, false);
    }
    case BW_FIND_LAST: {
        if (!need(c, 2))
            return false;
        if (f->stack[f->depth - 2].type != TY_STR || f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "find_last takes two str values: s part find_last");
        if (!settle(c, f->depth - 2) || !settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 2);
        rb = slot_of(c, f->depth - 1);
        f->depth -= 2;
        return settle_all(c) && emit(c, PNX_ABC(PNX_SFINDL, top_slot(c, BANK_I, 1), ra, rb)) != NONE &&
               guard_op(c, TY_INT);
    }
    case BW_COMPARE: { // s t compare : -1, 0 or 1 by byte order
        if (!need(c, 2))
            return false;
        if (f->stack[f->depth - 2].type != TY_STR || f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "compare takes two str values");
        if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb))
            return false;
        f->depth -= 2;
        const uint32_t dst = top_slot(c, BANK_I, 1);
        return emit_def(c, PNX_ABC(PNX_SCMP, dst, ra, rb), BANK_I) != NONE && push_slot(c, TY_INT) && advance(c);
    }
    case BW_FIXED: { // x n fmt.fixed : n decimals, n a constant 0 to 18 (D0113)
        if (!need(c, 2))
            return false;
        const entry *digits = &f->stack[f->depth - 1];
        if (f->stack[f->depth - 2].type != TY_FLOAT || digits->type != TY_INT)
            return type_error(c, "fmt.fixed takes a float and the digits after the point: x 2 fmt.fixed");
        if (digits->kind != E_CONST || digits->value < 0 || digits->value > 18)
            return type_error(c, "the digits of fmt.fixed are a constant 0 to 18: x 2 fmt.fixed");
        const uint32_t n = (uint32_t)digits->value;
        --f->depth;
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        const uint32_t scratch = top_slot(c, BANK_S, 2) + 1;
        if (emit(c, PNX_ABC(PNX_RMARK, scratch, 0, 0)) == NONE || emit(c, PNX_ABC(PNX_RCATD, scratch, ra, PNX_DEC_FIXED + n)) == NONE ||
            !push_slot(c, TY_STR))
            return false;
        return move_slot(c, TY_STR, slot_of(c, f->depth - 1), scratch) && advance(c);
    }
    case BW_HEX:
    case BW_BIN:
    case BW_HEX_PAD:
    case BW_ZERO_PAD:
    case BW_PAD_LEFT:
    case BW_PAD_RIGHT: { // text built in the region
        const bool two = w->id != BW_HEX && w->id != BW_BIN;
        const bool text = w->id == BW_PAD_LEFT || w->id == BW_PAD_RIGHT, bits = w->id != BW_ZERO_PAD && !text;
        if (!need(c, two ? 2 : 1))
            return false;
        const tid given = f->stack[f->depth - (two ? 2 : 1)].type;
        if ((text ? given != TY_STR : given != TY_INT && narrow_width(c, given) == NONE) ||
            (two && f->stack[f->depth - 1].type != TY_INT))
            return type_error(c, two ? "this procedure takes a value and a width" : "this procedure takes an int or a narrow integer");
        // the hex and binary words print the bits of the width (RFC-0025)
        if ((bits ? !pattern_of(c, f->depth - (two ? 2 : 1), &ra) : !reg_of(c, f->depth - (two ? 2 : 1), &ra)) ||
            (two && !reg_of(c, f->depth - 1, &rb)))
            return false;
        f->depth -= two ? 2 : 1;
        const uint32_t scratch = top_slot(c, BANK_S, 2) + 1;
        const bool u64 = narrow_width(c, given) == PNX_W_64;
        const uint32_t op = w->id == BW_HEX ? PNX_ABC(PNX_RCATX, scratch, ra, 0)
                          : w->id == BW_BIN ? PNX_ABC(PNX_RCATX, scratch, ra, 1)
                          : w->id == BW_HEX_PAD ? PNX_ABC(PNX_RCATXW, scratch, ra, rb)
                          : w->id == BW_ZERO_PAD ? PNX_ABC(u64 ? PNX_RCATUW : PNX_RCATW, scratch, ra, rb)
                          : w->id == BW_PAD_LEFT ? PNX_ABC(PNX_RPADL, scratch, ra, rb)
                                                 : PNX_ABC(PNX_RPADR, scratch, ra, rb);
        if (emit(c, PNX_ABC(PNX_RMARK, scratch, 0, 0)) == NONE || emit(c, op) == NONE || !push_slot(c, TY_STR))
            return false;
        return move_slot(c, TY_STR, slot_of(c, f->depth - 1), scratch) && advance(c);
    }
    case BW_LEN:
    case BW_IS_EMPTY: {
        if (on_coll && w->module == 0) {
            if (!need_coll(c, &g, &gi))
                return false;
            if (g->kind == GK_INDEX || g->kind == GK_POOL)
                return type_error(c, g->kind == GK_POOL ? "a pool does not count its rows; this procedure is not supported for it"
                                                        : "an index has no length; ask its table");
            if (g->kind == GK_BUFFER) { // the length of its contents
                const uint32_t view = top_slot(c, BANK_S, 1), dst = top_slot(c, BANK_I, 1);
                if (emit(c, PNX_ABX(PNX_BVIEW, view, gi)) == NONE || emit_def(c, PNX_ABC(PNX_SLEN, dst, view, 0), BANK_I) == NONE)
                    return false;
                if (w->id == BW_LEN)
                    return push_slot(c, TY_INT) && advance(c);
                f->def_at = NONE;
                return push(c, (entry){.type = TY_BOOL, .kind = E_COND, .op = PNX_JEQI, .a = (uint8_t)dst, .b = 0}) &&
                       advance(c);
            }
            if (g->kind == GK_ARRAY && gi < REF_GLOBAL) { // an array is always full
                return push(c, w->id == BW_LEN ? (entry){.type = TY_INT, .kind = E_CONST, .value = g->capacity}
                                               : (entry){.type = TY_BOOL, .kind = E_CONST, .value = 0}) &&
                       advance(c);
            }
            const uint32_t dst = top_slot(c, BANK_I, 1);
            if (emit_def(c, PNX_ABX(PNX_GLEN, dst, gi), BANK_I) == NONE)
                return false;
            if (w->id == BW_LEN)
                return push_slot(c, TY_INT) && advance(c);
            f->def_at = NONE;
            return push(c, (entry){.type = TY_BOOL, .kind = E_COND, .op = PNX_JEQI, .a = (uint8_t)dst, .b = 0}) &&
                   advance(c);
        }
        if (w->module == 0)
            return type_error(c, "this procedure takes the name of an array, list, queue or buffer; of a str it is str.len");
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "this procedure takes a str");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        const uint32_t dst = top_slot(c, BANK_I, 1);
        if (emit_def(c, PNX_ABC(PNX_SLEN, dst, ra, 0), BANK_I) == NONE)
            return false;
        if (w->id == BW_LEN)
            return push_slot(c, TY_INT) && advance(c);
        f->def_at = NONE;
        return push(c, (entry){.type = TY_BOOL, .kind = E_COND, .op = PNX_JEQI, .a = (uint8_t)dst, .b = 0}) &&
               advance(c);
    }
    case BW_BYTE_AT: {
        if (!need(c, 2))
            return false;
        if (f->stack[f->depth - 2].type != TY_STR || f->stack[f->depth - 1].type != TY_INT)
            return type_error(c, "byte_at takes a str and an index: s i byte_at");
        if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb))
            return false;
        f->depth -= 2;
        const uint32_t dst = top_slot(c, BANK_I, 1);
        return emit_def(c, PNX_ABC(PNX_SBYTE, dst, ra, rb), BANK_I) != NONE && push_slot(c, (tid)(TY_NARROW + PNX_W_U8)) && advance(c);
    }
    case BW_IDX: { // i names idx
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        if (g->kind != GK_ARRAY && g->kind != GK_LIST)
            return type_error(c, "idx reads a cell of an array or a list");
        if (f->stack[f->depth - 1].type != TY_INT)
            return type_error(c, "idx takes an index and the name: i names idx");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        if (g->strcap) { // a view of the cell's text
            const uint32_t row = top_slot(c, BANK_I, 1);
            if (emit_g(c, PNX_ROW, row, ra, gi) == NONE || !push_slot(c, TY_STR))
                return false;
            return emit_def(c, PNX_ABC(PNX_FGETS, slot_of(c, f->depth - 1), row, 0), BANK_S) != NONE &&
                   emit(c, PNX_FIELD(gi, 0, g->strcap)) != NONE && advance(c);
        }
        const uint32_t dst = top_slot(c, BANK_I, 1);
        return emit_g_def(c, g->record != NONE ? PNX_ROW : PNX_AGET, dst, ra, gi, BANK_I) != NONE &&
               push_slot(c, g->type) && advance(c);
    }
    case BW_ADD_ROW: { // names add_row : a new zeroed row at the end of a list of records
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->kind != GK_LIST || g->record == NONE)
            return type_error(c, "add_row adds to a list of records");
        if (!settle_all(c))
            return false;
        return emit(c, PNX_ABX(PNX_ADDROW, top_slot(c, BANK_I, 1), gi)) != NONE && guard_op(c, g->type);
    }
    case BW_NONE: // names none : the "no row" of that table
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->record == NONE)
            return type_error(c, "none is the missing row of a table of records");
        return push(c, (entry){.type = g->type, .kind = E_CONST, .value = 0}) && advance(c);
    case BW_IS_NONE:
    case BW_ROW_INDEX: {
        if (!need(c, 1))
            return false;
        if (!is_row(f->stack[f->depth - 1].type) && !(w->id == BW_IS_NONE && is_block(f->stack[f->depth - 1].type)))
            return type_error(c, "this procedure takes a row of a table (is_none also a procedure value)");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        if (w->id == BW_IS_NONE)
            return push(c, (entry){.type = TY_BOOL, .kind = E_COND, .op = PNX_JEQI, .a = (uint8_t)ra, .b = 0}) &&
                   advance(c);
        const uint32_t dst = top_slot(c, BANK_I, 1);
        return emit_def(c, PNX_ABC(PNX_ADDI, dst, ra, (uint8_t)(int8_t)-1), BANK_I) != NONE && push_slot(c, TY_INT) &&
               advance(c);
    }
    case BW_MAX:
    case BW_MIN: { // the larger or the smaller of two int values
        if (!need(c, 2))
            return false;
        if (f->stack[f->depth - 1].type != f->stack[f->depth - 2].type ||
            num_base(c, f->stack[f->depth - 1].type) != TY_INT)
            return type_error(c, "this procedure takes two int values, or two of the same declared type");
        if (!settle(c, f->depth - 2) || !reg_of(c, f->depth - 1, &rb))
            return false;
        const uint32_t dst = slot_of(c, f->depth - 2);
        if (emit(c, w->id == BW_MAX ? PNX_ABC(PNX_JLE, rb, dst, 1) : PNX_ABC(PNX_JLE, dst, rb, 1)) == NONE ||
            emit(c, PNX_ABC(PNX_MOVI, dst, rb, 0)) == NONE)
            return false;
        --f->depth;
        return advance(c);
    }
    case BW_CAPACITY:
        if (!need_coll(c, &g, &gi))
            return false;
        if (gi >= REF_GLOBAL) // through a reference: asked when it runs
            return emit_def(c, PNX_ABX(PNX_GCAP, top_slot(c, BANK_I, 1), gi), BANK_I) != NONE && push_slot(c, TY_INT) &&
                   advance(c);
        return push(c, (entry){.type = TY_INT, .kind = E_CONST, .value = g->capacity}) && advance(c);
    case BW_IS_FULL: {
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->kind != GK_ARRAY && g->kind != GK_LIST && g->kind != GK_QUEUE)
            return type_error(c, "is_full asks an array, a list or a queue");
        if (g->kind == GK_ARRAY)
            return push(c, (entry){.type = TY_BOOL, .kind = E_CONST, .value = 1}) && advance(c);
        const uint32_t dst = top_slot(c, BANK_I, 2);
        if (emit(c, PNX_ABX(PNX_GLEN, dst, gi)) == NONE)
            return false;
        if (gi >= REF_GLOBAL) { // the capacity of a collection a reference names, when it runs
            if (emit(c, PNX_ABX(PNX_GCAP, dst + 1, gi)) == NONE)
                return false;
            f->def_at = NONE;
            return push(c, (entry){.type = TY_BOOL, .kind = E_COND, .op = PNX_JEQ, .a = (uint8_t)dst, .b = (uint8_t)(dst + 1)}) &&
                   advance(c);
        }
        if (fits8(g->capacity))
            return push(c, (entry){.type = TY_BOOL, .kind = E_COND, .op = PNX_JEQI, .a = (uint8_t)dst,
                                   .b = (uint8_t)g->capacity}) && advance(c);
        if (!load_int(c, dst + 1, g->capacity))
            return false;
        f->def_at = NONE;
        return push(c, (entry){.type = TY_BOOL, .kind = E_COND, .op = PNX_JEQ, .a = (uint8_t)dst, .b = (uint8_t)(dst + 1)}) &&
               advance(c);
    }
    case BW_CLEAR:
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->kind == GK_INDEX || g->kind == GK_POOL)
            return type_error(c, g->kind == GK_POOL ? "a pool is emptied by freeing its rows"
                                                    : "an index is not cleared by itself; remove its rows");
        return emit(c, PNX_ABX(g->kind == GK_BUFFER ? PNX_BCLEAR : PNX_GCLEAR, 0, gi)) != NONE && advance(c);
    case BW_APPEND:
    case BW_APPEND_INT:
    case BW_APPEND_BYTE: { // value buf append : fails when the buffer is full
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        if (g->kind != GK_BUFFER)
            return type_error(c, "this procedure appends to a buffer");
        const tid given = f->stack[f->depth - 1].type;
        if (w->id == BW_APPEND ? given != TY_STR
            : w->id == BW_APPEND_INT ? given != TY_INT && narrow_width(c, given) == NONE
                                     : given != (tid)(TY_NARROW + PNX_W_U8))
            return type_error(c, w->id == BW_APPEND ? "append takes a str"
                                 : w->id == BW_APPEND_INT ? "append_int takes an int or a narrow integer"
                                                          : "append_byte takes a u8");
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
        if (!settle_all(c))
            return false;
        if (w->id != BW_APPEND && w->id != BW_APPEND_INT)
            return emit_g(c, PNX_BPUT, ra, PNX_W_U8, gi) != NONE && guard_op(c, TY_NONE);
        if (w->id == BW_APPEND_INT && narrow_width(c, given) == PNX_W_64) { // unsigned: through the region
            const uint32_t scratch = top_slot(c, BANK_S, 2) + 1;
            return emit(c, PNX_ABC(PNX_RMARK, scratch, 0, 0)) != NONE && emit(c, PNX_ABC(PNX_RCATU, scratch, ra, 0)) != NONE &&
                   emit(c, PNX_ABX(PNX_BCAT, scratch, gi)) != NONE && guard_op(c, TY_NONE);
        }
        return emit(c, w->id == BW_APPEND ? PNX_ABX(PNX_BCAT, ra, gi) : PNX_ABX(PNX_BCATI, ra, gi)) != NONE &&
               guard_op(c, TY_NONE);
    }
    case BW_CONTENTS: // buf contents : a view of what the buffer holds now
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->kind != GK_BUFFER)
            return type_error(c, "contents gives the text of a buffer");
        if (!push_slot(c, TY_STR))
            return false;
        return emit_def(c, PNX_ABX(PNX_BVIEW, slot_of(c, f->depth - 1), gi), BANK_S) != NONE && advance(c);
    case BW_ALLOC: { // nodes alloc : a free row of the pool, owned; fails when none is left
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->kind != GK_POOL)
            return type_error(c, "alloc takes a row from a pool");
        if (!settle_all(c))
            return false;
        if (emit(c, PNX_ABX(PNX_PALLOC, top_slot(c, BANK_I, 1), gi)) == NONE || !advance(c))
            return false;
        sig got = {.n_out = 1, .fails = true};
        got.out[0] = g->type;
        got.out_owned[0] = true;
        const uint32_t base[2] = {0, 0}, in[2] = {0, 0};
        return guard(c, &got, base, in, false);
    }
    case BW_FREE:
    case BW_IS_ALIVE: { // row nodes free : gives the row back; using it afterwards is a fault
        if (!need_coll(c, &g, &gi))
            return false;
        c->sink = w->id == BW_FREE;
        if (!need(c, 1))
            return false;
        if (g->kind != GK_POOL || f->stack[f->depth - 1].type != g->type)
            return type_error(c, "this procedure takes a row of a pool and the pool: row nodes free");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        if (w->id == BW_FREE) {
            (void)give(c, f->depth - 1); // an owned row is spent; a row read from a field is simply freed
            --f->depth;
            return emit(c, PNX_ABX(PNX_PFREE, ra, gi)) != NONE && advance(c);
        }
        --f->depth;
        const uint32_t dst = top_slot(c, BANK_I, 1);
        return emit_g_def(c, PNX_PALIVE, dst, ra, gi, BANK_I) != NONE && push_slot(c, TY_BOOL) && advance(c);
    }
    case BW_PUT:        // v jobs put : fails when the queue is full
    case BW_WAIT_PUT: { // v jobs wait_put : yields while it is full; fails when the task was cancelled
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        if (g->kind != GK_QUEUE)
            return type_error(c, w->id == BW_PUT ? "put adds to a queue" : "wait_put adds to a queue");
        if (f->stack[f->depth - 1].type != g->type)
            return type_error(c, "the value has another type than the queue holds");
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
        return settle_all(c) && emit(c, PNX_ABX(w->id == BW_PUT ? PNX_QPUT : PNX_QWPUT, ra, gi)) != NONE &&
               guard_op(c, TY_NONE);
    }
    case BW_WAIT_TAKE: // jobs wait_take : the oldest value, yielding while the queue is empty
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->kind != GK_QUEUE)
            return type_error(c, "wait_take reads the front of a queue");
        return settle_all(c) && emit(c, PNX_ABX(PNX_QWTAKE, top_slot(c, BANK_I, 1), gi)) != NONE && guard_op(c, g->type);
    case BW_PEEK:
    case BW_TAKE:
        if (w->module == 0) { // jobs take : the oldest value; fails when the queue is empty
            if (!need_coll(c, &g, &gi))
                return false;
            if (g->kind != GK_QUEUE)
                return type_error(c, "take and peek read the front of a queue");
            if (!settle_all(c))
                return false;
            return emit(c, PNX_ABX(w->id == BW_TAKE ? PNX_QTAKE : PNX_QPEEK, top_slot(c, BANK_I, 1), gi)) != NONE &&
                   guard_op(c, g->type);
        }
        [[fallthrough]]; // str.take
    case BW_SKIP:
    case BW_TAKE_LAST:
    case BW_SKIP_LAST: { // s n take : a view, as many bytes as there are
        if (!need(c, 2))
            return false;
        if (f->stack[f->depth - 2].type != TY_STR || f->stack[f->depth - 1].type != TY_INT)
            return type_error(c, "this procedure takes a str and a count: s n take");
        if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb))
            return false;
        const uint32_t dst = slot_of(c, f->depth - 2);
        const uint32_t op = w->id == BW_TAKE ? PNX_STAKE : w->id == BW_SKIP ? PNX_SSKIP
                          : w->id == BW_TAKE_LAST ? PNX_STAKEL : PNX_SSKIPL;
        if (emit_def(c, PNX_ABC(op, dst, ra, rb), BANK_S) == NONE)
            return false;
        f->depth -= 2;
        return push_slot(c, TY_STR) && advance(c);
    }
    case BW_STARTS_WITH:
    case BW_ENDS_WITH:
    case BW_CONTAINS: { // s part starts_with
        if (!need(c, 2))
            return false;
        if (f->stack[f->depth - 2].type != TY_STR || f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "this procedure takes two str values: s part starts_with");
        if (!reg_of(c, f->depth - 2, &ra) || !reg_of(c, f->depth - 1, &rb))
            return false;
        f->depth -= 2;
        const uint32_t dst = top_slot(c, BANK_I, 1);
        const uint32_t op = w->id == BW_STARTS_WITH ? PNX_SPRE : w->id == BW_ENDS_WITH ? PNX_SSUF : PNX_SHAS;
        return emit_def(c, PNX_ABC(op, dst, ra, rb), BANK_I) != NONE && push_slot(c, TY_BOOL) && advance(c);
    }
    case BW_REPLACE: { // s old new replace : a new string in the region
        if (!need(c, 3))
            return false;
        for (uint32_t k = 1; k <= 3; ++k) {
            if (f->stack[f->depth - k].type != TY_STR)
                return type_error(c, "replace takes three str values: s old new replace");
        }
        if (!settle(c, f->depth - 3) || !settle(c, f->depth - 2) || !settle(c, f->depth - 1))
            return false;
        const uint32_t base = slot_of(c, f->depth - 3);
        (void)slot_of(c, f->depth - 1);
        f->depth -= 3;
        return emit(c, PNX_ABC(PNX_SREPL, base, base, base + 1)) != NONE && emit(c, base + 2) != NONE &&
               push_slot(c, TY_STR) && advance(c);
    }
    case BW_LOOKUP: { // key index lookup : the row with that key, or failure
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        if (g->kind != GK_INDEX)
            return type_error(c, "lookup takes a key and the name of an index: key by_name lookup");
        const field *key = (const field *)c->fields.ptr + g->key;
        if (f->stack[f->depth - 1].type != key->type)
            return type_error(c, "the key has another type than the key field of the index");
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
        if (!settle_all(c))
            return false;
        const tid row = gsym(c, g->table)->type; // through a parameter: a row of the table it names (RFC-0065)
        return emit_g(c, key->is_str ? PNX_IXGETS : PNX_IXGET, top_slot(c, BANK_I, 1), ra, gi) != NONE &&
               guard_op(c, row);
    }
    case BW_INSERT:
    case BW_REMOVE: { // row index insert : fails when the key is there already
        if (!need_coll(c, &g, &gi))
            return false;
        c->sink = w->id == BW_INSERT; // insert takes a row just taken from a pool over (RFC-0038)
        if (!need(c, 1))
            return false;
        if (g->kind != GK_INDEX)
            return type_error(c, "this procedure takes a row and the name of an index: row by_name insert");
        if (f->stack[f->depth - 1].type != gsym(c, g->table)->type)
            return type_error(c, "the row belongs to another table than the index");
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        // an owned row is spent; when it does not go in, it goes back to its pool
        const bool owned = w->id == BW_INSERT && give(c, f->depth - 1);
        --f->depth;
        if (w->id == BW_REMOVE)
            return emit(c, PNX_ABX(PNX_IXDEL, ra, gi)) != NONE && advance(c);
        return settle_all(c) && emit(c, PNX_ABX(owned ? PNX_IXPUTO : PNX_IXPUT, ra, gi)) != NONE &&
               guard_op(c, TY_NONE);
    }
    case BW_HAS: { // key index has : is a row with that key in the index
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        if (g->kind != GK_INDEX)
            return type_error(c, "has takes a key and the name of an index: key by_name has");
        const field *key = (const field *)c->fields.ptr + g->key;
        if (f->stack[f->depth - 1].type != key->type)
            return type_error(c, "the key has another type than the key field of the index");
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
        const uint32_t dst = top_slot(c, BANK_I, 1);
        return emit_g_def(c, key->is_str ? PNX_IXHASS : PNX_IXHAS, dst, ra, gi, BANK_I) != NONE &&
               push_slot(c, TY_BOOL) && advance(c);
    }
    case BW_PUSH: { // v names push : fails when the list is full
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        if (g->kind != GK_LIST || g->record != NONE)
            return type_error(c, g->record != NONE ? "a list of records grows with add_row"
                                                   : "push adds to a list; an array is always full");
        if (f->stack[f->depth - 1].type != g->type)
            return type_error(c, "the value pushed has another type than the cells of the list");
        const entry *pushed = &f->stack[f->depth - 1];
        if (pushed->owned || (pushed->src && f->locals[pushed->src - 1].state == L_OWNS)) // RFC-0031
            return type_error(c, "push can fail and lose an owned row; store it with set, into a field or into a global");
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
        if (!settle_all(c))
            return false;
        uint32_t too_long = NONE;
        if (g->strcap) { // RFC-0032: a text too long fails with err.range under push's guard
            const uint32_t t = top_slot(c, BANK_I, 2);
            if (emit(c, PNX_ABC(PNX_SLEN, t, ra, 0)) == NONE || emit(c, PNX_ABX(PNX_LOADI, t + 1, g->strcap)) == NONE ||
                emit(c, PNX_ABC(PNX_JLE, t, t + 1, 2)) == NONE ||
                emit(c, PNX_ABX(PNX_SETFAIL, 0, PINAX_ERR_RANGE)) == NONE || !jump_later(c, &too_long))
                return false;
        }
        if (emit(c, PNX_ABX(g->strcap ? PNX_LPUSHS : PNX_LPUSH, ra, gi)) == NONE)
            return false;
        if (too_long != NONE) // over LPUSHS, to the guard's failure word
            land(c, &too_long);
        return guard_op(c, TY_NONE);
    }
    // ---- tasks (RFC-0005): a task is a value of the type its set names ----
    case BW_SPAWN: { // block workers spawn : a task that will run the block; fails when the set is full
        if (!need_coll(c, &g, &gi) || !need(c, 1))
            return false;
        const tid type = f->stack[f->depth - 1].type;
        const sig *bs = is_block(type) ? (const sig *)c->btypes.ptr + (type - TY_BLOCK) : NULL;
        if (g->kind != GK_TASKS || !bs || bs->n_in || bs->n_out || bs->fails)
            return type_error(c, "spawn takes a block that takes and gives nothing, and a set of tasks: do ... end workers spawn");
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
        return settle_all(c) && emit_g(c, PNX_TSPAWN, top_slot(c, BANK_I, 1), ra, gi) != NONE &&
               guard_op(c, row_type(gi));
    }
    case BW_TASK_TAG: // n task_tag : the running task's tag, told to the host when it faults (RFC-0029 P-L6)
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_INT)
            return type_error(c, "task_tag takes an int");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        return emit(c, PNX_ABC(PNX_TTAG, ra, 0, 0)) != NONE && advance(c);
    case BW_YIELD: // gives the run to whoever resumed this task; fails once the task was cancelled
        return settle_all(c) && emit(c, PNX_ABX(PNX_TYIELD, 0, 0)) != NONE && guard_op(c, TY_NONE);
    case BW_RESUME:
    case BW_IS_DONE:
    case BW_CANCEL: { // t resume : runs the task to its next yield; true when it has ended
        if (!need(c, 1))
            return false;
        const tid type = f->stack[f->depth - 1].type;
        gi = is_row(type) ? row_global(type) : NONE;
        if (gi == NONE || gsym(c, gi)->kind != GK_TASKS)
            return type_error(c, "this procedure takes a task");
        if (w->id == BW_RESUME && !settle_all(c))
            return false;
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        if (w->id == BW_CANCEL)
            return emit(c, PNX_ABX(PNX_TCANCEL, ra, gi)) != NONE && advance(c);
        const uint32_t dst = top_slot(c, BANK_I, 1);
        return emit_g_def(c, w->id == BW_RESUME ? PNX_TRESUME : PNX_TDONE, dst, ra, gi, BANK_I) != NONE &&
               push_slot(c, TY_BOOL) && advance(c);
    }
    case BW_RUN_ALL: { // workers run_all : resumes the tasks of the set in turn until all have ended
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->kind != GK_TASKS)
            return type_error(c, "run_all takes a set of tasks");
        return settle_all(c) && emit(c, PNX_ABX(PNX_TRUNALL, 0, gi)) != NONE && advance(c);
    }
    case BW_POP: { // names pop : fails when the list is empty
        if (!need_coll(c, &g, &gi))
            return false;
        if (g->kind != GK_LIST || g->record != NONE)
            return type_error(c, "pop takes from a list of values; a list of records has no pop");
        if (!settle_all(c))
            return false;
        if (g->strcap) // the text is copied into the region: the cell is free for the next push
            return emit(c, PNX_ABX(PNX_LPOPS, top_slot(c, BANK_S, 1), gi)) != NONE && guard_op(c, g->type);
        return emit(c, PNX_ABX(PNX_LPOP, top_slot(c, BANK_I, 1), gi)) != NONE && guard_op(c, g->type);
    }
    case BW_FIND:
    case BW_TO_INT: {
        const uint32_t args = w->id == BW_FIND ? 2 : 1;
        if (!need(c, args))
            return false;
        for (uint32_t k = 0; k < args; ++k) {
            if (f->stack[f->depth - 1 - k].type != TY_STR)
                return type_error(c, w->id == BW_FIND ? "find takes two str values: s part find" : "to_int takes a str");
            if (!settle(c, f->depth - 1 - k))
                return false;
        }
        ra = slot_of(c, f->depth - args);
        rb = slot_of(c, f->depth - 1);
        f->depth -= args;
        if (!settle_all(c))
            return false;
        const uint32_t dst = top_slot(c, BANK_I, 1);
        return emit(c, w->id == BW_FIND ? PNX_ABC(PNX_SFIND, dst, ra, rb) : PNX_ABC(PNX_TOINT, dst, ra, 0)) != NONE &&
               guard_op(c, TY_INT);
    }
    case BW_TO_DEC: { // s N str.to_dec : the text read as a dec(N); fails with format
        if (!need(c, 2))
            return false;
        const entry n = f->stack[f->depth - 1];
        if (f->stack[f->depth - 2].type != TY_STR || n.type != TY_INT || n.kind != E_CONST || n.value < 0 || n.value > 18)
            return type_error(c, "to_dec takes a str and the digits after the point, a constant 0 to 18: s 2 str.to_dec");
        --f->depth;
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
        if (!settle_all(c))
            return false;
        return emit(c, PNX_ABC(PNX_STODEC, top_slot(c, BANK_I, 1), ra, (uint32_t)n.value)) != NONE &&
               guard_op(c, (tid)(TY_DEC + (uint32_t)n.value));
    }
    case BW_RESCALE: { // d M rescale : the dec(N) as a dec(M); fewer digits are rounded half away from zero
        if (!need(c, 2))
            return false;
        const entry m = f->stack[f->depth - 1];
        const tid   from = f->stack[f->depth - 2].type;
        if (!is_dec(from) || m.type != TY_INT || m.kind != E_CONST || m.value < 0 || m.value > 18)
            return type_error(c, "rescale takes a dec(N) and the digits after the point, a constant 0 to 18: d 2 rescale");
        --f->depth;
        const uint32_t to = (uint32_t)m.value, n = from - TY_DEC;
        if (to == n)
            return advance(c);
        const uint32_t dst = slot_of(c, f->depth - 1);
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        if (to < n) {
            if (emit_def(c, PNX_ABC(PNX_DRESC, dst, ra, n - to), BANK_I) == NONE)
                return false;
        } else { // more digits: exact, a fault when it does not fit
            const uint32_t k = top_slot(c, BANK_I, 1);
            if (!load_int(c, k, pnx_pow10[to - n]) || emit_def(c, PNX_ABC(PNX_MUL, dst, ra, k), BANK_I) == NONE)
                return false;
        }
        --f->depth;
        return push_slot(c, (tid)(TY_DEC + to)) && advance(c);
    }
    case BW_TO_STR: { // the decimal text, in the region
        if (!need(c, 1))
            return false;
        const tid type = f->stack[f->depth - 1].type;
        if (!is_number(c, type))
            return type_error(c, "to_str takes an int, a float, a dec(N) or a narrow integer");
        if (!reg_of(c, f->depth - 1, &ra))
            return false;
        --f->depth;
        const uint32_t scratch = top_slot(c, BANK_S, 2) + 1;
        if (emit(c, PNX_ABC(PNX_RMARK, scratch, 0, 0)) == NONE || emit(c, decimal_op(c, type, ra, scratch)) == NONE ||
            !push_slot(c, TY_STR))
            return false;
        return move_slot(c, TY_STR, slot_of(c, f->depth - 1), scratch) && advance(c);
    }
    case BW_F_ADD: case BW_F_SUB: case BW_F_MUL: case BW_F_DIV: {
        static const uint8_t subs[] = {PNX_FL_ADD, PNX_FL_SUB, PNX_FL_MUL, PNX_FL_DIV};
        return float_op(c, true, subs[w->id - BW_F_ADD], TY_FLOAT, TY_FLOAT,
                        "f.add, f.sub, f.mul and f.div take two float values; an int is made a float with f.from_int");
    }
    case BW_F_NEG: case BW_F_ABS:
        return float_op(c, false, w->id == BW_F_NEG ? PNX_FU_NEG : PNX_FU_ABS, TY_FLOAT, TY_FLOAT, "f.neg and f.abs take a float");
    case BW_IS_NAN: case BW_IS_FINITE:
        return float_op(c, false, w->id == BW_IS_NAN ? PNX_FU_IS_NAN : PNX_FU_IS_FINITE, TY_FLOAT, TY_BOOL,
                        "f.is_nan and f.is_finite take a float");
    case BW_TO_FLOAT:
        return float_op(c, false, PNX_FU_FROM_INT, TY_INT, TY_FLOAT, "f.from_int takes an int (str.to_float reads a str)");
    case BW_F_TO_INT: // toward zero; a NaN or a value outside int is the fault overflow
        return float_op(c, false, PNX_FU_TO_INT, TY_FLOAT, TY_INT, "f.to_int takes a float (str.to_int reads a str)");
    case BW_F_SQRT: case BW_F_FLOOR: case BW_F_CEIL: case BW_F_TRUNC: case BW_F_ROUND: { // D0121; exp to atan2 are math
        static const uint8_t subs[] = {PNX_FU_SQRT, PNX_FU_FLOOR, PNX_FU_CEIL, PNX_FU_TRUNC, PNX_FU_ROUND};
        return float_op(c, false, subs[w->id - BW_F_SQRT], TY_FLOAT, TY_FLOAT,
                        "f.sqrt, f.floor, f.ceil, f.trunc and f.round take a float");
    }
    case BW_F_MIN: case BW_F_MAX:
        return float_op(c, true, w->id == BW_F_MIN ? PNX_FL_MIN : PNX_FL_MAX, TY_FLOAT, TY_FLOAT,
                        "f.min and f.max take two float values");
    case BW_NEAR: return float_near(c);
    case BW_STR_TO_FLOAT: { // s str.to_float : the text read as a float; fails with format
        if (!need(c, 1))
            return false;
        if (f->stack[f->depth - 1].type != TY_STR)
            return type_error(c, "to_float takes a str");
        if (!settle(c, f->depth - 1))
            return false;
        ra = slot_of(c, f->depth - 1);
        --f->depth;
        if (!settle_all(c))
            return false;
        return emit(c, PNX_ABC(PNX_STODEC, top_slot(c, BANK_I, 1), ra, PNX_DEC_FLOAT)) != NONE && guard_op(c, TY_FLOAT);
    }
    case BW_ASSERT: { // a fault when the value is false
        entry e;
        if (!pop_cond(c, &e))
            return false;
        return cond_jump(c, &e, 1) && emit(c, PNX_ABX(PNX_FAULT, 0, PINAX_ERR_FAILED)) != NONE && advance(c);
    }
    default: return syntax(c, "this procedure follows the end of its block");
    }
}
