// pinax_compile_body.h - part of the compiler: literals, one token of a body, defer.
// Not a header: pinax_compile.c includes it once, in its place, so that it shares that file's
// translation unit and its static names (RFC-0059 Q8, RFC-0063 section 10).

// ---- literals -----------------------------------------------------------------------------

// Adds the text of a string token to the constants.
static bool add_string(comp *c, const pnx_token *tp, uint32_t *index) {
    const pnx_token t = *tp;
    const uint32_t offset = c->strbytes.n; // in this load's bytes
    uint32_t length = 0;
    if (t.body_length) {
        // room first: the decoded text is never longer than the body
        for (uint32_t k = 0; k < t.body_length; ++k) {
            if (!vec_push(c, &c->strbytes, 1))
                return false;
        }
        uint8_t *out = (uint8_t *)c->strbytes.ptr + offset;
        if (t.kind == PNX_T_STRING && t.escapes) {
            length = pnx_lex_decode(c->lx, &t, out);
        } else {
            __builtin_memcpy(out, c->lx->source + t.body, t.body_length);
            length = t.body_length;
        }
        c->strbytes.n = offset + length;
    }
    pnx_sconst *k = vec_push(c, &c->sconst, sizeof(pnx_sconst));
    if (!k)
        return false;
    *k = (pnx_sconst){c->base_strbytes + offset, length};
    if (c->base_sconst + c->sconst.n - 1 > 0xffffu)
        return syntax(c, "too many string constants");
    *index = c->base_sconst + c->sconst.n - 1;
    return true;
}

static bool push_string(comp *c, uint32_t index) {
    if (!push_slot(c, TY_STR))
        return false;
    c->f->stack[c->f->depth - 1].born = 0; // the text of a literal is not in the region
    c->f->stack[c->f->depth - 1].lit = (uint16_t)(index + 1);
    return emit_def(c, PNX_ABX(PNX_LOADKS, slot_of(c, c->f->depth - 1), index), BANK_S) != NONE;
}

static bool string_literal(comp *c) {
    uint32_t index;
    return add_string(c, &c->tok, &index) && push_string(c, index);
}

static const struct {
    const char *name;
    int64_t     value;
} err_names[] = {
    {"failed", PINAX_ERR_FAILED},       {"overflow", PINAX_ERR_OVERFLOW}, {"div_zero", PINAX_ERR_DIV_ZERO},
    {"range", PINAX_ERR_RANGE},         {"full", PINAX_ERR_FULL},         {"depth", PINAX_ERR_DEPTH},
    {"stale", PINAX_ERR_STALE},         {"cancelled", PINAX_ERR_CANCELLED},
    {"interrupted", PINAX_ERR_INTERRUPTED}, {"deadlock", PINAX_ERR_DEADLOCK}, {"argument", PINAX_ERR_ARGUMENT},
    {"not_found", PINAX_ERR_NOT_FOUND}, {"format", PINAX_ERR_FORMAT},     {"state", PINAX_ERR_STATE},
};

// err.range, err.not_found ...: the numbers of pinax_err (RFC-0009 section 3.5).
static bool err_constant(name n, int64_t *value) {
    for (size_t k = 0; k < sizeof err_names / sizeof err_names[0]; ++k) {
        if (name_is(n, err_names[k].name)) {
            *value = err_names[k].value;
            return true;
        }
    }
    return false;
}

// ---- one token of a body ------------------------------------------------------------------

// The name of a global in a body: a scalar is read; an array, list, buffer or index is named.
static bool read_global(comp *c, uint32_t g) {
    fn *f = c->f;
    const globalsym *sym = (const globalsym *)c->globals.ptr + g;
    if (sym->kind != GK_SCALAR)
        return push(c, (entry){.type = TY_COLL, .kind = E_SLOT, .value = g}) && advance(c);
    if (sym->strcap) { // stored text: the one row of a table of one
        const uint32_t one = top_slot(c, BANK_I, 1);
        if (!push_slot(c, TY_STR) || emit(c, PNX_ABX(PNX_LOADI, one, 1)) == NONE)
            return false;
        return emit_def(c, PNX_ABC(PNX_FGETS, slot_of(c, f->depth - 1), one, 0), BANK_S) != NONE &&
               emit(c, PNX_FIELD(g, 0, sym->strcap)) != NONE && advance(c);
    }
    if (!push_slot(c, sym->type))
        return false;
    return emit_def(c, PNX_ABX(PNX_GETG, slot_of(c, f->depth - 1), g), BANK_I) != NONE && advance(c);
}

// The constant `module.name` names, when that module is a source in use that exports it; NULL otherwise.
static const constant *module_const(comp *c, name path) {
    uint32_t dot = 0;
    while (dot < path.length && path.text[dot] != '.')
        ++dot;
    name real;
    if (dot == path.length || !module_of(c, (name){path.text, dot}, &real))
        return NULL;
    const uint32_t source = source_module(c, real);
    if (source == NONE)
        return NULL;
    const name n = {path.text + dot + 1, path.length - dot - 1};
    const uint32_t k = name_first(c, &c->ix_consts, &c->consts, sizeof(constant), n, 0, c->base.consts, constant_from, source);
    return k == NONE ? NULL : (const constant *)c->consts.ptr + k;
}

// A word, constant or global that module `m` exports, written m.name here.
static bool module_symbol(comp *c, uint16_t m, name n) {
    uint32_t k = name_first(c, &c->ix_words, &c->words, sizeof(wordsym), n, 0, c->base.words, wordsym_from, m);
    if (k != NONE && ((const wordsym *)c->words.ptr)[k].inl) { // another module's inline procedure (RFC-0063)
        if (((const wordsym *)c->words.ptr)[k].inl == INL_BLOCK)
            return syntax(c, "this inline procedure takes a block written right before it: do ... end NAME");
        const pnx_token at = c->tok;
        return advance(c) && inline_expand(c, k, NULL, at.line, at.column);
    }
    if (k != NONE)
        return call_word(c, &((const wordsym *)c->words.ptr)[k].sig, k);
    k = name_first(c, &c->ix_consts, &c->consts, sizeof(constant), n, 0, c->base.consts, constant_from, m);
    if (k != NONE) {
        const constant *x = (const constant *)c->consts.ptr + k;
        if (x->type == TY_STR)
            return push_string(c, (uint32_t)x->value) && advance(c);
        return push(c, (entry){.type = x->type, .kind = E_CONST, .value = x->value}) && advance(c);
    }
    k = name_first(c, &c->ix_globals, &c->globals, sizeof(globalsym), n, 0, c->base.globals, globalsym_from, m);
    if (k != NONE)
        return read_global(c, k);
    k = name_first(c, &c->ix_externs, &c->externs, sizeof(externsym), n, 0, c->base.externs, externsym_from, m);
    if (k != NONE)
        return call_host(c, ((const externsym *)c->externs.ptr)[k].host);
    return error(c, PINAX_ERR_NOT_FOUND, "the module exports nothing of this name");
}

// Whether module `real` (as `use` names it) has `n` for code to name: a word, or a constant or
// global it exports (RFC-0040 part C). json, csv and bytes make some words from their names; for
// them the forms are tested, and a name of such a form that is no word is refused at its path.
static bool module_has(comp *c, name real, name n) {
    const uint32_t source = source_module(c, real);
    if (source != NONE)
        return name_first(c, &c->ix_words, &c->words, sizeof(wordsym), n, 0, c->base.words, wordsym_from, source) != NONE ||
               name_first(c, &c->ix_consts, &c->consts, sizeof(constant), n, 0, c->base.consts, constant_from, source) != NONE ||
               name_first(c, &c->ix_globals, &c->globals, sizeof(globalsym), n, 0, c->base.globals, globalsym_from, source) != NONE ||
               name_first(c, &c->ix_externs, &c->externs, sizeof(externsym), n, 0, c->base.externs, externsym_from, source) != NONE;
    const uint8_t standard = standard_module(real);
    static const char *const json_names[] = {"object", "object_end", "array", "array_end", "key", "string", "number",
                                             "boolean", "null", "begin_object", "end_object", "begin_array", "end_array",
                                             "put_null", "put_int", "put_bool", "put_dec", "put_float", "put_key", "put_str", "pack",
                                             "unpack", "next", "skip"};
    static const char *const csv_names[] = {"end_line", "fields", "next", "pack", "put", "put_bool", "put_dec", "put_float", "put_int",
                                            "skip", "unpack"};
    static const char *const classes[] = {"digit", "alpha", "alnum", "space", "upper_case", "lower_case", "hex_digit", "punct"};
    const char *const *names = standard == 8 ? json_names : standard == 9 ? csv_names : standard == 1 ? classes : NULL;
    const size_t       count = standard == 8 ? sizeof json_names / sizeof json_names[0]
                               : standard == 9 ? sizeof csv_names / sizeof csv_names[0]
                               : standard == 1 ? sizeof classes / sizeof classes[0] : 0;
    for (size_t k = 0; k < count; ++k) {
        if (name_is(n, names[k]))
            return true;
    }
    if (standard == 10)
        return sheet_find(n) != NULL || sheet_const(n, &(int64_t){0});
    if (standard == 11 || standard == 12)
        return txw_find(standard, n) != NULL || txw_const(standard, n, &(int64_t){0}) ||
               (standard == 11 && name_is(n, "items")) || (standard == 12 && name_is(n, "blocks"));
    if (standard == 8 && txw_find(8, n))
        return true;
    if (standard == 5)
        return name_is(n, "pack") || name_is(n, "unpack") || name_is(n, "packed_size") ||
               (n.length > 4 && (__builtin_memcmp(n.text, "get_", 4) == 0 || __builtin_memcmp(n.text, "put_", 4) == 0));
    if (standard)
        return standard != 8 && standard != 9 && find_builtin(n, standard) != NULL;
    return find_host(c, real, n) != NONE;
}

// A word, a constant or a field named by a path: module.name, or record.field when module is no
// module in use; also a bare name found through the search order (RFC-0040 part C).
static tid f_top_type(const comp *c) {
    return c->f->stack[c->f->depth - 1].type;
}
static bool path_word(comp *c, name module, name n) {
    if (name_is(module, "err")) {
        int64_t value;
        if (!err_constant(n, &value))
            return error(c, PINAX_ERR_NOT_FOUND, "there is no error number of this name");
        return push(c, (entry){.type = TY_ERR, .kind = E_CONST, .value = value}) && advance(c);
    }
    if (c->data_only)
        return syntax(c, "a data source calls no procedures and reads no fields; only literals, const names and stores");
    if (name_is(module, "args")) // the words that read an args value (RFC-0049); the module needs no use
        return txw_word(c, 13, n);
    name real;
    if (!module_of(c, module, &real)) {
        // the source's own module name: one of its procedures (RFC-0064 I1, S1), the way other sources write it
        const name self = c->module < c->srcmods.n ? ((const name *)c->srcmods.ptr)[c->module] : (name){0};
        uint32_t   index;
        if (self.length && name_eq(module, self) && find_word(c, n, &index)) {
            const uint8_t inl = ((const wordsym *)c->words.ptr + index)->inl;
            if (inl == INL_BLOCK)
                return syntax(c, "this inline procedure takes a block written right before it: do ... end NAME");
            if (inl) {
                const pnx_token at = c->tok;
                return advance(c) && inline_expand(c, index, NULL, at.line, at.column);
            }
            return call_word(c, &((const wordsym *)c->words.ptr + index)->sig, index);
        }
        const fwd *ahead = self.length && name_eq(module, self) ? find_fwd(c, n, &index) : NULL;
        if (ahead)
            return call_word(c, &ahead->sig, FWD_MARK | index);
        return field_access(c, false) && advance(c); // not a module in use: a field of a record
    }
    module = real;
    const uint32_t source = source_module(c, module);
    if (source != NONE)
        return module_symbol(c, (uint16_t)source, n);
    const uint8_t standard = standard_module(module);
    if (standard == 1) { // the byte classes of str.span
        static const char *const classes[] = {"digit",      "alpha",      "alnum",     "space",
                                            "upper_case", "lower_case", "hex_digit", "punct"};
        for (uint32_t k = 0; k < sizeof classes / sizeof classes[0]; ++k) {
            if (name_is(n, classes[k]))
                return push(c, (entry){.type = TY_INT, .kind = E_CONST, .value = k + 1}) && advance(c);
        }
    }
    if (standard == 8 || standard == 9) { // json, csv
        if (c->data_only)
            return syntax(c, "a data source calls no procedures; only literals, const names and stores");
        return standard == 8 ? json_word(c, n) : csv_word(c, n);
    }
    if (standard == 10) { // sheet
        if (c->data_only)
            return syntax(c, "a data source calls no procedures; only literals, const names and stores");
        return sheet_word(c, n);
    }
    if (standard == 11 || standard == 12) { // toml, md
        if (c->data_only)
            return syntax(c, "a data source calls no procedures; only literals, const names and stores");
        return txw_word(c, standard, n);
    }
    if (standard == 5) { // bytes: the name says the width
        if (c->data_only)
            return syntax(c, "a data source calls no procedures; only literals, const names and stores");
        return bytes_word(c, n);
    }
    if (standard) { // a word of a standard module
        if (c->data_only)
            return syntax(c, "a data source calls no procedures; only literals, const names and stores");
        const struct builtin *bw = find_builtin(n, standard);
        if (!bw)
            return error(c, PINAX_ERR_NOT_FOUND, "the module has no procedure of this name");
        return builtin(c, bw);
    }
    if (c->data_only)
        return syntax(c, "a data source calls no procedures; only literals, const names and stores");
    if (name_is(n, "rows") && find_host(c, module, n) == NONE) { // st MODULE.rows : the rows of a statement, one a turn (RFC-0051)
        const uint32_t step = find_host(c, module, cname("step"));
        sig            ss;
        if (step == NONE || !host_sig(c, &c->st->hosts[step], &ss))
            return error(c, PINAX_ERR_NOT_FOUND, "the module has no procedure of this name");
        if (!need(c, 1) || f_top_type(c) != ss.in[0])
            return type_error(c, "rows takes the statement of a host module that has a step procedure: st MODULE.rows do to n ... end each or_fail");
        return settle(c, c->f->depth - 1) && (c->sql_host = step, true) &&
               push(c, (entry){.type = TY_STEM, .kind = E_SLOT, .op = STEM_SQL}) && advance(c);
    }
    const uint32_t host = find_host(c, module, n);
    if (host == NONE)
        return error(c, PINAX_ERR_NOT_FOUND, "the module has no procedure of this name");
    return call_host(c, host);
}

static bool body_name(comp *c) {
    fn *f = c->f;
    name n = tok_name(c), module = {0};
    if (c->tok.kind == PNX_T_PATH) {
        uint32_t dot = 0;
        while (n.text[dot] != '.')
            ++dot;
        module = (name){n.text, dot};
        n = (name){n.text + dot + 1, n.length - dot - 1};
        return path_word(c, module, n);
    } else {
        inl_ctx *x = active_ctx(c);
        if (x && x->kind == IN_BODY && x->block_name.length && name_eq(n, x->block_name)) // act call (RFC-0063)
            return inline_block(c, x);
        if (name_is(n, "zip") && f->depth >= f->floor + 2 && !find_local(f, n) && find_global(c, n) == NONE &&
            (f->stack[f->depth - 1].type == TY_COLL ||
             (f->stack[f->depth - 1].type == TY_STEM && f->stack[f->depth - 1].op == STEM_RANGE)))
            return do_zip(c);
        if (f->depth > f->floor && adapter_id(n)) { // after a rail: skip, head, step, rev (RFC-0050)
            const tid top = f->stack[f->depth - 1].type;
            if (top == TY_STEM || (top == TY_COLL && !find_local(f, n) && find_global(c, n) == NONE))
                return do_adapter(c, adapter_id(n));
        }
        const local *l = find_local(f, n);
        if (l && c->inl_def != NONE && f == c->word_fn && is_block(l->type) && f->sig->n_in &&
            (uint32_t)(l - f->locals) == f->sig->n_in - 1u && ((const wordsym *)c->words.ptr + c->inl_def)->inl == INL_BLOCK) {
            pnx_lexer peek = *c->lx; // the block of an inline procedure is only called (RFC-0063)
            pnx_token next;
            if (!pnx_lex_next(&peek, &next) || next.kind != PNX_T_NAME || !name_is((name){peek.source + next.start, next.length}, "call"))
                return type_error(c, "a block parameter is only called: act call");
        }
        if (l) {
            if (l->state == L_MOVED)
                return type_error(c, "this local gave its owned value away; it holds nothing to read");
            if (l->stale)
                return type_error(c, "this str was made after a mark that was released since; the region may hold "
                                     "other bytes there now");
            if (is_ref(l->type)) // a collection parameter: used as the name of the collection
                return push(c, (entry){.type = TY_COLL, .kind = E_LOCAL, .reg = l->reg, .value = REF_GLOBAL + l->reg}) &&
                       advance(c);
            if (!push(c, (entry){.type = l->type, .kind = E_LOCAL, .reg = l->reg, .src = (uint8_t)(l - f->locals + 1)}))
                return false;
            f->stack[f->depth - 1].born = l->born;
            return advance(c);
        }
        const constant *k = find_const(c, n);
        if (k) {
            if (k->type == TY_STR)
                return push_string(c, (uint32_t)k->value) && advance(c);
            return push(c, (entry){.type = k->type, .kind = E_CONST, .value = k->value}) && advance(c);
        }
        const uint32_t g = find_global(c, n);
        if (g != NONE)
            return read_global(c, g);
        if (c->data_only)
            return syntax(c, "a data source calls no procedures; only literals, const names and stores");
        uint32_t index;
        const bool core_named = core_proc(n); // a bare core name is the core's, though this source exports one (RFC-0064 I1)
        if (!core_named && find_word(c, n, &index)) {
            const uint8_t inl = ((const wordsym *)c->words.ptr + index)->inl;
            if (inl == INL_BLOCK) // RFC-0063
                return syntax(c, "this inline procedure takes a block written right before it: do ... end NAME");
            if (inl) {
                const pnx_token at = c->tok;
                return advance(c) && inline_expand(c, index, NULL, at.line, at.column);
            }
            return call_word(c, &((const wordsym *)c->words.ptr + index)->sig, index);
        }
        if ((index = find_extern(c, n)) != NONE)
            return call_host(c, ((const externsym *)c->externs.ptr + index)->host);
        const fwd *ahead = core_named ? NULL : find_fwd(c, n, &index);
        if (ahead)
            return call_word(c, &ahead->sig, FWD_MARK | index);
        { // n u8, n low_u8 (RFC-0025)
            uint32_t   width;
            const bool low = low_name(n, &width);
            if (low || narrow_name(n, &width))
                return narrow_convert(c, width, low);
        }
        if (name_is(n, "dec")) { // n dec(N) : the int n as n.00..., exact; a fault when it does not fit
            tid made;
            if (!advance(c) || !dec_scale(c, &made) || !need(c, 1))
                return false;
            if (f->stack[f->depth - 1].type != TY_INT)
                return type_error(c, "dec(N) is made from an int: 5 dec(2) is 5.00; rescale changes the digits of a dec");
            const uint32_t scale = made - TY_DEC;
            if (scale) {
                const uint32_t dst = slot_of(c, f->depth - 1), k = top_slot(c, BANK_I, 1);
                uint32_t ra;
                if (!reg_of(c, f->depth - 1, &ra) || !load_int(c, k, pnx_pow10[scale]) ||
                    emit_def(c, PNX_ABC(PNX_MUL, dst, ra, k), BANK_I) == NONE)
                    return false;
                --f->depth;
                return push_slot(c, made);
            }
            f->stack[f->depth - 1].type = made;
            return true;
        }
        const tid made = type_of_name(c, n);
        if (base_of(c, made) != made || name_is(n, "raw")) { // 5 meters ; m raw
            if (!need(c, 1))
                return false;
            entry *e = &f->stack[f->depth - 1];
            if (name_is(n, "raw")) {
                if (is_narrow(e->type)) { // the int held: a u64 as its bits (RFC-0025)
                    e->type = TY_INT;
                    return advance(c);
                }
                if (base_of(c, e->type) == e->type)
                    return type_error(c, "raw takes a value of a declared type or of a narrow type and gives its plain value");
                e->type = base_of(c, e->type);
            } else {
                if (e->type != base_of(c, made))
                    return type_error(c, "a declared type is made from a value of the type it is declared with");
                e->type = made;
            }
            return advance(c);
        }
        const core_word *w = find_core(n);
        if (w)
            return core(c, w);
        const struct builtin *bw = find_builtin(n, 0);
        if (bw)
            return builtin(c, bw);
        // the modules of the order, left to right (RFC-0040 part C, RFC-0041)
        for (uint32_t k = 0; k < c->n_search; ++k) {
            if (module_has(c, c->module_real[c->search[k]], n))
                return path_word(c, c->modules[c->search[k]], n);
        }
        // not a name of the core: say so when it is a word of a module, which is written with it
        if (find_builtin(n, 1) || find_builtin(n, 2) || find_builtin(n, 3) || find_builtin(n, 4) || find_builtin(n, 6) ||
            find_builtin(n, 7))
            return error(c, PINAX_ERR_NOT_FOUND, "a procedure of a module is written with the module: str.len, fmt.hex");
        for (uint32_t k = 0; k < c->st->n_hosts; ++k) {
            if (name_eq(cname(c->st->hosts[k].name), n) && module_used(c, cname(c->st->hosts[k].module)))
                return error(c, PINAX_ERR_NOT_FOUND, "a procedure of a module is written with the module: io.println");
        }
        if (name_is(n, "search")) // search (io, str) of 0.21 (RFC-0041)
            return error(c, PINAX_ERR_NOT_FOUND, "search is now set_order: set_order io str .");
        if (outside_local(c, n)) // RFC-0063
            return outside_error(c);
        return error(c, PINAX_ERR_NOT_FOUND, "this name is not declared before this place");
    }
    return true;
}

// The stack as it stands, in words, for the listing and for the values a line leaves.
static void stack_text(const comp *c, const fn *f, char *out, size_t cap) {
    size_t n = 0;
    for (uint32_t k = 0; k < f->depth; ++k) {
        if (f->stack[k].hidden)
            continue;
        const tid t = f->stack[k].type;
        const name tn = t == TY_COLL ? cname("(names)") : t == TY_STEM ? cname("(rail)")
                        : is_block(t) ? cname("word") : type_name(c, t);
        if (n + tn.length + 2 >= cap)
            break;
        if (n)
            out[n++] = ' ';
        __builtin_memcpy(out + n, tn.text, tn.length);
        n += tn.length;
    }
    if (!n && cap > 8) {
        __builtin_memcpy(out, "(empty)", 7);
        n = 7;
    }
    out[n] = '\0';
}

// see: one message for every line of a definition, saying what the stack holds after it.
static void see_line(comp *c, uint32_t next_line) {
    if (c->see && c->see_line && c->see_line != next_line && c->st->diag && c->f != c->top_fn) {
        char text[200] = "stack: ";
        stack_text(c, c->f, text + 7, sizeof text - 7);
        const pinax_str file = {(const unsigned char *)c->file, __builtin_strlen(c->file)};
        const pinax_str message = {(const unsigned char *)text, __builtin_strlen(text)};
        PNX_CALL_OUT(c->st, PNX_CB_DIAG, c->st->diag(c->st->diag_user, file, c->see_line, 0, message));
    }
    c->see_line = next_line;
}

// ---- defer --------------------------------------------------------------------------------

// Reads the body of a defer up to its end, at the place where the lexer stands. With `keep`
// the code stays (a place that leaves the block); without it everything is taken back and the
// body was only checked (where the defer is written). `taken` gets the locals whose owned
// value the body gives.
static bool defer_body(comp *c, bool keep, uint64_t *taken) {
    fn *f = c->f;
    const uint32_t depth = f->depth, floor = f->floor, n_locals = f->n_locals, n_blocks = f->n_blocks;
    const uint8_t  nloc[2] = {f->nloc[0], f->nloc[1]}, marks = f->marks;
    const uint32_t code_n = f->code.n, lines_n = f->lines.n, dlocals_n = f->dlocals.n, releases = f->releases;
    const uint32_t last_check = f->last_check;
    const bool     dead = f->dead, in_defer = c->in_defer, see = c->see;
    lstate         states[MAX_LOCALS];
    save_owns(f, states);
    f->floor = depth; // the body sees nothing that was on the stack
    f->dead = false;
    c->in_defer = true;
    c->see = false;
    while (!(is_word(c, PNX_KW_end) && f->n_blocks == n_blocks)) {
        if (c->tok.kind == PNX_T_END)
            return syntax(c, "the defer is not closed by end");
        if (!body_token(c))
            return false;
    }
    c->in_defer = in_defer;
    c->see = see;
    if (f->dead)
        return type_error(c, "a defer runs to its end; it does not leave the procedure or a loop");
    if (!settle_all(c))
        return false;
    if (f->depth != depth)
        return type_error(c, "a defer leaves the stack as it found it");
    *taken = 0;
    for (uint32_t k = 0; k < n_locals; ++k) {
        if (states[k].state == L_OWNS && f->locals[k].state == L_MOVED)
            *taken |= (uint64_t)1 << k;
    }
    for (uint32_t k = n_locals; k < f->n_locals; ++k) { // `or_else (e)` names end with the body
        if (f->locals[k].drec != NONE)
            ((dlocal *)f->dlocals.ptr)[f->locals[k].drec].to = f->code.n;
    }
    f->n_locals = n_locals;
    f->nloc[0] = nloc[0];
    f->nloc[1] = nloc[1];
    f->floor = floor;
    f->dead = dead;
    f->def_at = NONE;
    f->tail_at = NONE;
    if (!keep) {
        f->code.n = code_n;
        f->lines.n = lines_n;
        f->dlocals.n = dlocals_n;
        f->marks = marks;
        f->releases = releases;
        f->last_check = last_check;
        restore_owns(f, states, n_locals);
    }
    return true;
}

// Runs, as code here, the defers of the blocks from `from` inward (0: all of the word), the
// last written first. The owned values they give count as given on this path.
static bool emit_defers(comp *c, uint32_t from) {
    fn *f = c->f;
    for (uint32_t k = f->n_defers; k-- > 0;) {
        const deferred *d = &f->defers[k];
        if (d->block < from)
            continue;
        const pnx_lexer lx = *c->lx;
        const pnx_token tok = c->tok;
        c->lx->at = d->at;
        c->lx->line = d->line;
        c->lx->line_start = d->line_start;
        uint64_t taken;
        if (!advance(c) || !defer_body(c, true, &taken))
            return false;
        *c->lx = lx;
        c->tok = tok;
    }
    return true;
}

// Whether a defer of a block from `from` inward is waiting.
static bool defers_from(const fn *f, uint32_t from) {
    return f->n_defers && f->defers[f->n_defers - 1].block >= from;
}

// defer ... end : written right in a word's body, a loop's body or a do block.
static bool do_defer(comp *c) {
    fn *f = c->f;
    if (f->is_top)
        return syntax(c, "defer belongs inside a definition");
    if (f->n_blocks && f->blocks[f->n_blocks - 1]->kind != B_LOOP && f->blocks[f->n_blocks - 1]->kind != B_DO &&
        f->blocks[f->n_blocks - 1]->kind != B_INLINE && f->blocks[f->n_blocks - 1]->kind != B_IBLOCK)
        return syntax(c, "defer is written right in a procedure's body, a loop's body or a do block, not in a branch");
    for (uint32_t k = 0; k < f->n_blocks; ++k) {
        if (f->blocks[k]->fails_rail)
            return syntax(c, "a defer is not written inside the block of a rail that can fail yet");
    }
    if (f->n_defers == MAX_DEFERS)
        return syntax(c, "a procedure has at most 16 defers");
    if (!advance(c))
        return false;
    deferred *d = &f->defers[f->n_defers];
    *d = (deferred){.at = c->tok.start, .line = c->tok.line, .line_start = c->tok.start - (c->tok.column - 1),
                    .block = f->n_blocks};
    uint64_t taken;
    if (!defer_body(c, false, &taken))
        return false;
    for (uint32_t k = 0; k < f->n_locals; ++k) {
        if (taken >> k & 1u)
            f->locals[k].deferred = true;
    }
    ++f->n_defers;
    return advance(c); // past the end of the defer
}

// 0 n range xs zip: an array or a list right after a range, when zip comes next (RFC-0064 I4)
static bool range_then_zip(comp *c, const pnx_token *t) {
    fn *f = c->f;
    const entry top = f->stack[f->depth - 1];
    if (top.op != STEM_RANGE || top.nad || (t->kind != PNX_T_NAME && t->kind != PNX_T_PATH) ||
        (t->kind == PNX_T_NAME && find_local(f, tok_name(c))))
        return false;
    if (name_is(tok_name(c), "zip"))
        return find_global(c, tok_name(c)) == NONE;
    uint32_t g = NONE;
    if (t->kind == PNX_T_PATH) { // MODULE.xs: a global of a source module in use
        const name full = tok_name(c);
        uint32_t dot = 0;
        while (full.text[dot] != '.')
            ++dot;
        name real;
        const uint32_t m = module_of(c, (name){full.text, dot}, &real) ? source_module(c, real) : NONE;
        const name n = {full.text + dot + 1, full.length - dot - 1};
        if (m != NONE && name_first(c, &c->ix_words, &c->words, sizeof(wordsym), n, 0, c->base.words, wordsym_from, (uint16_t)m) == NONE)
            g = name_first(c, &c->ix_globals, &c->globals, sizeof(globalsym), n, 0, c->base.globals, globalsym_from, (uint16_t)m);
    } else {
        g = find_global(c, tok_name(c));
    }
    if (g == NONE || (gsym(c, g)->kind != GK_ARRAY && gsym(c, g)->kind != GK_LIST))
        return false;
    pnx_lexer peek = *c->lx;
    pnx_token next;
    return pnx_lex_next(&peek, &next) && next.kind == PNX_T_NAME && name_is((name){peek.source + next.start, next.length}, "zip");
}

static bool body_token(comp *c) {
    fn *f = c->f;
    if (c->see)
        see_line(c, c->tok.line);
    const uint32_t line = c->inl_line ? c->inl_line : c->tok.line; // an expansion's code is the call's (RFC-0063 D1)
    if (c->st->trace && c->f != c->top_fn && !f->dead && !c->data_only && (line != c->trace_line || c->trace_f != f)) {
        c->trace_line = line;
        c->trace_f = f;
        if (line && emit(c, PNX_ABX(PNX_TRACE, 0, line > 0xffffu ? 0xffffu : line)) == NONE)
            return false;
    }
    const pnx_token t = c->tok;
    if (f->n_blocks && f->blocks[f->n_blocks - 1]->kind == B_CASE)
        return case_item(c);
    // The end of a statement (RFC-0040 part F). A comma waits for nothing. A dot is a barrier: the
    // host finishes every effect begun before it (pinax_on_barrier).
    if (t.kind == PNX_T_RESERVED && t.word == PNX_KW_set_order)
        return syntax(c, "set_order stands at the top level, outside definitions and blocks");
    if (t.kind == PNX_T_RESERVED && t.word == PNX_KW_get_order)
        return syntax(c, "get_order stands at the top level, or inside set_order");
    if (t.kind == PNX_T_COMMA || t.kind == PNX_T_DOT) {
        if (t.kind == PNX_T_DOT && !f->dead && !c->data_only && emit(c, PNX_ABC(PNX_BARRIER, 0, 0, 0)) == NONE)
            return false;
        return advance(c);
    }
    if (c->data_only && t.kind == PNX_T_RESERVED && t.word != PNX_KW_true && t.word != PNX_KW_false &&
        t.word != PNX_KW_to && t.word != PNX_KW_set)
        return syntax(c, "a data source holds declarations, literals, stores and rows; this procedure is not allowed");
    const bool closer = t.kind == PNX_T_RESERVED && (t.word == PNX_KW_end || t.word == PNX_KW_else);
    if (f->dead && !closer)
        return syntax(c, "this code cannot be reached: the code before it always leaves");
    // a stem is taken at once by its block or by a word like sum
    if (f->depth > f->floor && f->stack[f->depth - 1].type == TY_STEM &&
        !(t.kind == PNX_T_RESERVED && (t.word == PNX_KW_do || t.word == PNX_KW_def)) &&
        !(t.kind == PNX_T_NAME && (name_is(tok_name(c), "sum") || name_is(tok_name(c), "minimum") ||
                                   name_is(tok_name(c), "maximum") || adapter_id(tok_name(c)))) &&
        !(t.kind == PNX_T_PATH && ends_with_word(tok_name(c), "join_into")) && !range_then_zip(c, &t))
        return type_error(c, "a rail is not a value: a block or a combining procedure takes it at once");
    // a pending condition survives only into the word that consumes it
    if (f->depth && f->stack[f->depth - 1].kind == E_COND) {
        const bool consumer = (t.kind == PNX_T_RESERVED && (t.word == PNX_KW_if || t.word == PNX_KW_while ||
                                                            t.word == PNX_KW_until)) ||
                              (t.kind == PNX_T_NAME && name_is(tok_name(c), "not"));
        if (!consumer && !settle(c, f->depth - 1))
            return false;
    }
    if (c->eval && t.kind == PNX_T_NAME && name_is(tok_name(c), "stack") && !find_local(f, tok_name(c)) &&
        !name_is_global(c, tok_name(c))) {
        // stack : a tool word of an interactive session (RFC-0009 section 6); it tells the types
        // on the stack at this place, as tool output (line 0 of the diagnostics)
        if (c->st->diag) {
            char text[200] = "stack: ";
            stack_text(c, f, text + 7, sizeof text - 7);
            const pinax_str file = {(const unsigned char *)c->file, __builtin_strlen(c->file)};
            const pinax_str message = {(const unsigned char *)text, __builtin_strlen(text)};
            PNX_CALL_OUT(c->st, PNX_CB_DIAG, c->st->diag(c->st->diag_user, file, 0, 0, message));
        }
        return advance(c);
    }
    switch (t.kind) {
    case PNX_T_INT:
        return push(c, (entry){.type = TY_INT, .kind = E_CONST, .value = t.integer}) && advance(c);
    case PNX_T_CHAR:
        return push(c, (entry){.type = char_type(c, &t), .kind = E_CONST, .value = t.integer}) && advance(c);
    case PNX_T_DEC: // 12.50 : a dec(2) of 1250 (RFC-0019)
        return push(c, (entry){.type = (tid)(TY_DEC + t.scale), .kind = E_CONST, .value = t.integer}) && advance(c);
    case PNX_T_FLOAT: { // 2.5e0, 1e-3, 0x1.8p1: a float (D0112); 2.5 without an exponent is a dec
        int64_t bits;
        __builtin_memcpy(&bits, &t.real, 8);
        return push(c, (entry){.type = TY_FLOAT, .kind = E_CONST, .value = bits}) && advance(c);
    }
    case PNX_T_STRING:
    case PNX_T_RAW:
    case PNX_T_TEXT: return string_literal(c) && advance(c);
    case PNX_T_NAME:
    case PNX_T_PATH: return body_name(c);
    case PNX_T_RESERVED: break;
    default: return syntax(c, "this token does not belong here");
    }
    if (c->in_defer && (t.word == PNX_KW_return || t.word == PNX_KW_fail || t.word == PNX_KW_break ||
                        t.word == PNX_KW_while || t.word == PNX_KW_until || t.word == PNX_KW_continue || t.word == PNX_KW_to || t.word == PNX_KW_set ||
                        t.word == PNX_KW_loop ||
                        t.word == PNX_KW_do || t.word == PNX_KW_defer || t.word == PNX_KW_case))
        return syntax(c, "a defer holds no return, fail, break, while, until, to, set, loop, do, case or defer");
    switch (t.word) {
    case PNX_KW_defer: return do_defer(c);
    case PNX_KW_true:
    case PNX_KW_false:
        return push(c, (entry){.type = TY_BOOL, .kind = E_CONST, .value = t.word == PNX_KW_true}) && advance(c);
    case PNX_KW_or: {
        const core_word *w = find_core(cname("or"));
        return core(c, w);
    }
    case PNX_KW_to: return store(c);
    case PNX_KW_set: return set_global(c);
    case PNX_KW_fits: return fits(c);
    case PNX_KW_if: return do_if(c);
    case PNX_KW_else: return do_else(c);
    case PNX_KW_loop: return do_loop(c);
    case PNX_KW_while:
    case PNX_KW_until:
    case PNX_KW_break:
    case PNX_KW_continue: return do_leave(c, t.word);
    case PNX_KW_return: {
        inl_ctx *x = active_ctx(c); // RFC-0063: the end of an expansion; a block does not return (L2)
        if (x && x->kind == IN_BLOCK)
            return syntax(c, "a block given to an inline procedure ends at its end or fails: it does not return");
        if (x) {
            if (!inline_return(c, x))
                return false;
            f->dead = true;
            return advance(c);
        }
        if (f->is_top)
            return syntax(c, "return belongs inside a definition");
        f->dead = true;
        return emit_return(c) && advance(c);
    }
    case PNX_KW_fail: {
        inl_ctx *x = active_ctx(c); // RFC-0063: the failure of an expansion
        if (x) {
            if (!need(c, 1))
                return false;
            if (f->stack[f->depth - 1].type != TY_ERR)
                return type_error(c, "fail takes an error number (err.not_found, or the e of or_else)");
            uint32_t reg;
            if (!reg_of(c, f->depth - 1, &reg))
                return false;
            --f->depth;
            if (!inline_fail(c, x, reg, false))
                return false;
            f->dead = true;
            return advance(c);
        }
        if (f->is_top || !f->sig->fails)
            return type_error(c, "fail needs `or fail` in the signature of this procedure");
        if (!need(c, 1))
            return false;
        entry *e = &f->stack[f->depth - 1];
        if (e->type != TY_ERR)
            return type_error(c, "fail takes an error number (err.not_found, or the e of or_else)");
        if (f->n_defers) { // the error is kept in its register while the defers run above it
            c->leaving = true;
            const bool ran = settle(c, f->depth - 1) && emit_defers(c, 0);
            c->leaving = false;
            if (!ran)
                return false;
            e = &f->stack[f->depth - 1];
        }
        if (!nothing_owned(c))
            return false;
        if (e->kind == E_CONST) {
            if (emit(c, PNX_ABX(PNX_FAIL, 0, (uint32_t)e->value)) == NONE)
                return false;
        } else {
            uint32_t reg;
            if (!reg_of(c, f->depth - 1, &reg) || emit(c, PNX_ABC(PNX_FAILR, reg, 0, 0)) == NONE)
                return false;
        }
        --f->depth;
        f->dead = true;
        return advance(c);
    }
    case PNX_KW_or_fail:
    case PNX_KW_or_return:
    case PNX_KW_or_else: return syntax(c, "this procedure follows a procedure that can fail, and nothing else");
    case PNX_KW_case: return syntax(c, "case is now match: c match when 1 2 do ... end otherwise ... end end");
    case PNX_KW_match: return do_case(c);
    case PNX_KW_cat: return do_cat(c);
    case PNX_KW_do:
    case PNX_KW_def: return do_block(c);
    case PNX_KW_ref: return ref_value(c);
    case PNX_KW_args: return do_args(c);
    case PNX_KW_end: {
        if (f->n_blocks == 0)
            return syntax(c, "end without anything open");
        block *b = f->blocks[f->n_blocks - 1];
        switch (b->kind) {
        case B_IF: return end_if(c, b) && advance(c);
        case B_LOOP: return end_loop(c, b) && advance(c);
        case B_ORELSE: return end_orelse(c, b) && advance(c);
        case B_OF: return end_of(c, b) && advance(c);
        default: return end_do(c, b);
        }
    }
    default: return syntax(c, "this construct is not supported by the compiler yet");
    }
}
