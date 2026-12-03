// pinax_compile_container.h - part of the compiler: the container.
// Not a header: pinax_compile.c includes it once, in its place, so that it shares that file's
// translation unit and its static names (RFC-0059 Q8, RFC-0063 section 10).

// ---- the container ------------------------------------------------------------------------

// Words are stored in the order of their code. Each definition was compiled into the word
// buffer and copied out here; the code outside definitions follows as one last word.
typedef struct image {
    vec      code;  // uint32_t, the words of this load: the program's code lies below `base`
    vec      lines; // uint32_t, the source line of each code word of this load
    uint32_t base;  // the code words the program holds already
} image;

// The number of the next code word.
static uint32_t im_pc(const image *im) {
    return im->base + im->code.n;
}

static bool append_code(comp *c, image *im, const fn *f) {
    for (uint32_t k = 0; k < f->code.n; ++k) {
        uint32_t *slot = vec_push(c, &im->code, sizeof(uint32_t));
        uint32_t *line = slot ? vec_push(c, &im->lines, sizeof(uint32_t)) : NULL;
        if (!line)
            return false;
        *slot = ((const uint32_t *)f->code.ptr)[k];
        *line = ((const uint32_t *)f->lines.ptr)[k];
    }
    return true;
}

// Calls of words that were only announced carry the number of the announcement; now that
// every word has its number, they get it.
static void patch_forward_calls(const comp *c, uint32_t *code, uint32_t n) {
    for (uint32_t i = 0; i < n;) {
        const uint32_t op = code[i] & 0xffu;
        if ((op == PNX_CALL || op == PNX_TCALL) && (code[i + 1] & FWD_MARK))
            code[i + 1] = ((const fwd *)c->fwds.ptr + (code[i + 1] & ~FWD_MARK))->index;
        i += pnx_ops_info[op].second ? 2 : 1;
    }
}

// Stores the value blocks finished since the last word was stored, in the order of their numbers.
static bool store_pending(comp *c, image *im) {
    if (c->nested)
        return true; // an outer block is still open; its number comes first
    const pending_code *all = c->pending.ptr;
    for (uint32_t done = 0; done < c->pending.n; ++done) {
        const pending_code *next = NULL;
        for (uint32_t k = 0; k < c->pending.n; ++k) { // few: pick the lowest number not stored yet
            if (all[k].code && (!next || all[k].word < next->word))
                next = &all[k];
        }
        ((wordsym *)c->words.ptr + next->word)->entry = im_pc(im);
        for (uint32_t k = 0; k < next->n; ++k) {
            uint32_t *slot = vec_push(c, &im->code, sizeof(uint32_t));
            uint32_t *line = slot ? vec_push(c, &im->lines, sizeof(uint32_t)) : NULL;
            if (!line)
                return false;
            *slot = next->code[k];
            *line = next->lines[k];
        }
        ((pending_code *)next)->code = NULL;
    }
    c->pending.n = 0;
    return true;
}

static void put_text(char *out, size_t cap, name n) {
    const size_t len = n.length < cap - 1 ? n.length : cap - 1;
    if (len) // an empty name may have no text (the work area of the sorts)
        __builtin_memcpy(out, n.text, len);
    out[len] = '\0';
}

#define LOAD_WORD PNX_LOAD_WORD

// What the item just compiled declared belongs to this module, and is exported when `export`
// stood before it. A data source exports all it declares.
static void mark_new(comp *c, struct counts *seen) {
    const bool out = c->exporting || c->data_only;
#define MARK(vec_, type_, field_)                                         \
    for (uint32_t k = seen->field_; k < c->vec_.n; ++k) {                 \
        type_ *e = (type_ *)c->vec_.ptr + k;                              \
        e->module = c->module;                                            \
        e->exported = e->exported || out;                                 \
    }                                                                     \
    seen->field_ = c->vec_.n
    MARK(words, wordsym, words);
    MARK(consts, constant, consts);
    MARK(globals, globalsym, globals);
    MARK(records, record, records);
    MARK(dtypes, dtype, dtypes);
    MARK(externs, externsym, externs);
#undef MARK
    c->exporting = false;
}

// A line of a session starts with the session stack as its inputs (RFC-0040 part A), unless it
// begins with the tool word `clear`, which empties it.
static bool session_inputs(comp *c) {
    // (the core's `clear` takes a collection before it, so at the start of a line it is this one)
    if (c->tok.kind == PNX_T_NAME && name_is(tok_name(c), "clear") && !find_word(c, tok_name(c), NULL) &&
        !find_const(c, tok_name(c)) && find_global(c, tok_name(c)) == NONE) {
        c->cleared = true;
        return advance(c);
    }
    const pinax_state *st = c->st;
    sig               *s = &c->eval_sig;
    for (uint32_t k = 0; k < st->eval_n; ++k)
        s->in[k] = st->eval_type[k];
    s->n_in = (uint8_t)st->eval_n;
    c->top_fn->sig = s;
    return bind_inputs(c, s);
}

static bool compile(comp *c, image *im, bool *has_top) {
    if (!advance(c))
        return false;
    if (is_word(c, PNX_KW_pinax)) { // pinax 2 : the source format version (RFC-0012, RFC-0017 section 3.7)
        if (!advance(c))
            return false;
        if (c->tok.kind != PNX_T_INT)
            return syntax(c, "pinax is followed by the source format version");
        static_assert(PINAX_FORMAT == 2, "the message below names the version");
        if (c->tok.integer != PINAX_FORMAT)
            return error(c, PINAX_ERR_FORMAT, "this source is written for another format version; this build reads version 2");
        if (!advance(c))
            return false;
    }
    if (c->eval && !session_inputs(c))
        return false;
    struct counts seen = c->base;
    while (c->tok.kind != PNX_T_END) {
        if (c->eval && c->tok.kind == PNX_T_NAME && !c->top_fn->n_blocks && c->top_fn->depth == c->eval_sig.n_in &&
            name_is(tok_name(c), "redefine") && !find_word(c, tok_name(c), NULL)) {
            // redefine word NAME (effect) ... end : a tool word of an interactive session
            if (!advance(c))
                return false;
            if (!is_word(c, PNX_KW_word) && !is_word(c, PNX_KW_def))
                return syntax(c, "redefine is followed by a procedure definition");
            c->redefining = true;
            continue;
        }
        if (c->eval && c->tok.kind == PNX_T_NAME && !c->top_fn->n_blocks && c->top_fn->depth == c->eval_sig.n_in &&
            (name_is(tok_name(c), "see") || name_is(tok_name(c), "list_words"))) {
            // tool words of an interactive session (RFC-0009 section 6)
            if (name_is(tok_name(c), "see")) {
                c->see = true;
            } else if (c->st->diag) {
                const wordsym *all = c->words.ptr;
                for (uint32_t k = 0; k < c->words.n; ++k) {
                    // "module.word effect": a module and a word name are 31 bytes at most, an effect 71
                    char effect[72], text[32 + 32 + sizeof effect];
                    if (all[k].name.text[0] == '(')
                        continue;
                    if (k < c->base.words) // a word of an earlier load: its signature as it was written
                        __builtin_memcpy(effect, c->st->words[k].signature, sizeof effect);
                    else if (!sig_text(c, &all[k].sig, effect, sizeof effect))
                        continue;
                    size_t n = 0;
                    const name module = ((const name *)c->srcmods.ptr)[all[k].module];
                    if (all[k].module != c->module && module.length) {
                        __builtin_memcpy(text, module.text, module.length);
                        n = module.length;
                        text[n++] = '.';
                    }
                    __builtin_memcpy(text + n, all[k].name.text, all[k].name.length);
                    n += all[k].name.length;
                    text[n++] = ' ';
                    __builtin_memcpy(text + n, effect, __builtin_strlen(effect) + 1);
                    const pinax_str file = {(const unsigned char *)c->file, __builtin_strlen(c->file)};
                    const pinax_str message = {(const unsigned char *)text, __builtin_strlen(text)};
                    PNX_CALL_OUT(c->st, PNX_CB_DIAG, c->st->diag(c->st->diag_user, file, 0, 0, message));
                }
            }
            if (!advance(c))
                return false;
            continue;
        }
        if (c->tok.kind == PNX_T_NAME && name_is(tok_name(c), "inline") && !c->top_fn->n_blocks &&
            c->top_fn->depth == (c->eval ? c->eval_sig.n_in : c->top_fn->floor) && !c->inlining &&
            !find_local(c->top_fn, tok_name(c)) && !name_is_global(c, tok_name(c))) {
            // inline def NAME ... : a procedure expanded where it is called (RFC-0063). `inline` is not
            // reserved: before anything but def, or where a name inline is visible, it is that name
            pnx_lexer peek = *c->lx;
            pnx_token next;
            if (pnx_lex_next(&peek, &next) && next.kind == PNX_T_RESERVED && next.word == PNX_KW_def) {
                c->inlining = true;
                if (!advance(c))
                    return false;
                continue;
            }
        }
        if (c->inlining && !is_word(c, PNX_KW_def))
            return syntax(c, "inline stands before def");
        if (is_word(c, PNX_KW_use)) {
            if (!use_module(c))
                return false;
        } else if (is_word(c, PNX_KW_set_order)) {
            if (!set_order(c))
                return false;
        } else if (is_word(c, PNX_KW_get_order)) {
            if (!get_order(c))
                return false;
        } else if (is_word(c, PNX_KW_export)) { // what other modules may name (RFC-0014)
            if (c->exporting || c->top_fn->n_blocks || !advance(c))
                return c->err == PINAX_OK ? syntax(c, "export stands once, before a definition or a declaration") : false;
            static const pnx_word_id may[] = {PNX_KW_word,  PNX_KW_def, PNX_KW_const,  PNX_KW_global, PNX_KW_array, PNX_KW_list,
                                              PNX_KW_queue, PNX_KW_pool,   PNX_KW_type,   PNX_KW_buffer,
                                              PNX_KW_index, PNX_KW_record, PNX_KW_forward, PNX_KW_bound, PNX_KW_shared,
                                              PNX_KW_row,   PNX_KW_extern, PNX_KW_tasks};
            bool ok = c->tok.kind == PNX_T_NAME && (name_is(tok_name(c), "err") || // a failure code (RFC-0037)
                                                    name_is(tok_name(c), "inline")); // RFC-0063
            for (uint32_t k = 0; k < sizeof may / sizeof may[0]; ++k)
                ok = ok || is_word(c, may[k]);
            if (!ok)
                return syntax(c, "export is followed by a definition or a declaration");
            c->exporting = true;
            continue;
        } else if (c->data_only && (is_word(c, PNX_KW_word) || is_word(c, PNX_KW_def) || is_word(c, PNX_KW_test) || is_word(c, PNX_KW_use))) {
            return syntax(c, "a data source defines no procedures and uses no modules");
        } else if (is_word(c, PNX_KW_word) || (is_word(c, PNX_KW_def) && c->top_fn->depth == (c->eval ? c->eval_sig.n_in : c->top_fn->floor)) ||
                   is_word(c, PNX_KW_test)) { // a def after a value is a block value, not a definition
            if (!definition(c, is_word(c, PNX_KW_test)))
                return false;
            ((wordsym *)c->words.ptr + c->def_index)->entry = im_pc(im);
            if (!append_code(c, im, c->word_fn) || !store_pending(c, im))
                return false;
            c->see_line = 0;
        } else if (is_word(c, PNX_KW_bound) && !c->top_fn->n_blocks) {
            // bound global | bound array : the host gives the storage (pinax_bind); until it does,
            // the declaration has storage of its own, so nothing is ever unbacked
            if (!advance(c))
                return false;
            const bool scalar = is_word(c, PNX_KW_global), bytes = is_word(c, PNX_KW_buffer);
            if (!scalar && !bytes && !is_word(c, PNX_KW_array))
                return syntax(c, "bound stands before global, array or buffer");
            pnx_lexer peek = *c->lx; // the name follows; the declaration may fill a slot announced earlier
            pnx_token named;
            if (!pnx_lex_next(&peek, &named))
                named.length = 0;
            const name bound_name = {c->lx->source + named.start, named.length};
            if (scalar ? !declare_global(c) : bytes ? !declare_buffer(c) : !declare_collection(c, GK_ARRAY))
                return false;
            const uint32_t gi = find_global(c, bound_name);
            if (gi == NONE)
                return syntax(c, "bound stands before global, array or buffer");
            ((globalsym *)c->globals.ptr + gi)->bound = true;
        } else if (is_word(c, PNX_KW_shared) && !c->top_fn->n_blocks) {
            // shared global | array | list | buffer | index : another state's storage, read only
            // (RFC-0020 section 4); until the host gives it, it is empty and runs are refused
            if (!advance(c))
                return false;
            const bool scalar = is_word(c, PNX_KW_global), bytes = is_word(c, PNX_KW_buffer),
                       list = is_word(c, PNX_KW_list), index = is_word(c, PNX_KW_index);
            if (!scalar && !bytes && !list && !index && !is_word(c, PNX_KW_array))
                return syntax(c, "shared stands before global, array, list, buffer or index");
            pnx_lexer peek = *c->lx;
            pnx_token named;
            if (!pnx_lex_next(&peek, &named))
                named.length = 0;
            const name shared_name = {c->lx->source + named.start, named.length};
            if (scalar ? !declare_global(c)
                : bytes ? !declare_buffer(c)
                : index ? !declare_index(c, true)
                        : !declare_collection(c, list ? GK_LIST : GK_ARRAY))
                return false;
            const uint32_t gi = find_global(c, shared_name);
            if (gi == NONE)
                return syntax(c, "shared stands before global, array, list, buffer or index");
            ((globalsym *)c->globals.ptr + gi)->shared = true;
        } else if (is_word(c, PNX_KW_extern) && !c->top_fn->n_blocks) {
            if (c->data_only)
                return syntax(c, "a data source names no C functions");
            if (!declare_extern(c))
                return false;
        } else if (is_word(c, PNX_KW_const) && !c->top_fn->n_blocks) {
            if (!declare_const(c))
                return false;
        } else if (c->tok.kind == PNX_T_NAME && name_is(tok_name(c), "err") && !c->top_fn->n_blocks) {
            if (!declare_err(c))
                return false;
        } else if (is_word(c, PNX_KW_global) && !c->top_fn->n_blocks) {
            if (!declare_global(c))
                return false;
        } else if ((is_word(c, PNX_KW_array) || is_word(c, PNX_KW_list) || is_word(c, PNX_KW_queue) ||
                    is_word(c, PNX_KW_pool)) &&
                   !c->top_fn->n_blocks) {
            if (!declare_collection(c, is_word(c, PNX_KW_array)   ? GK_ARRAY
                                       : is_word(c, PNX_KW_list)  ? GK_LIST
                                       : is_word(c, PNX_KW_queue) ? GK_QUEUE
                                                                  : GK_POOL))
                return false;
        } else if (is_word(c, PNX_KW_type) && !c->top_fn->n_blocks) {
            if (!declare_type(c))
                return false;
        } else if (is_word(c, PNX_KW_assign) && !c->top_fn->n_blocks) {
            if (!assign_item(c))
                return false;
        } else if (is_word(c, PNX_KW_buffer) && !c->top_fn->n_blocks) {
            if (!declare_buffer(c))
                return false;
        } else if (is_word(c, PNX_KW_tasks) && !c->top_fn->n_blocks) {
            if (c->data_only)
                return syntax(c, "a data source runs no code and declares no tasks");
            if (!declare_tasks(c))
                return false;
        } else if (is_word(c, PNX_KW_index) && !c->top_fn->n_blocks) {
            if (!declare_index(c, false))
                return false;
        } else if (is_word(c, PNX_KW_record) && !c->top_fn->n_blocks) {
            if (!declare_record(c))
                return false;
        } else if (is_word(c, PNX_KW_forward) && !c->top_fn->n_blocks) {
            if (!declare_forward(c))
                return false;
        } else if (is_word(c, PNX_KW_row) && !c->top_fn->n_blocks) {
            if (!row_item(c))
                return false;
        } else if (is_word(c, PNX_KW_pinax)) {
            return syntax(c, "the version line is the first thing in a source");
        } else if (!body_token(c) || !store_pending(c, im)) {
            return false;
        }
        mark_new(c, &seen);
    }
    mark_new(c, &seen);
    fn *top = c->top_fn;
    if (top->n_blocks)
        return syntax(c, "the source ends inside an open block");
    for (uint32_t k = c->sym_base[PNX_SYM_GLOBALS]; k < c->globals.n; ++k) { // earlier loads announced none left
        if (((const globalsym *)c->globals.ptr + k)->forward)
            return type_error(c, "a table announced by forward is never declared");
    }
    for (uint32_t k = 0; k < c->fwds.n; ++k) {
        if (((const fwd *)c->fwds.ptr + k)->index == NONE)
            return type_error(c, "a procedure announced by forward is never defined");
    }
    if (!sort_work(c))
        return false;
    *has_top = top->code.n != 0 || top->depth != 0;
    if (*has_top) {
        if (top->depth && !top->dead && !c->eval)
            return type_error(c, "values are left on the stack at the end of the source");
        if (c->eval && !top->dead) { // what a line of a session leaves is what its code gives
            sig *s = &c->eval_sig;
            for (uint32_t k = 0; k < top->depth; ++k) {
                const tid t = top->stack[k].type;
                if (s->n_out == MAX_PARAMS || t == TY_COLL || t == TY_STEM || top->stack[k].owned)
                    return type_error(c, s->n_out == MAX_PARAMS ? "the session stack holds at most 16 values"
                                         : top->stack[k].owned  ? "the line leaves an owned value that nothing takes"
                                                                : "the line leaves a name or a rail, which is not a value");
                s->out[s->n_out++] = t;
            }
            top->sig = s;
            if (!emit_return(c))
                return false;
        } else if (!top->dead && emit(c, PNX_ABC(PNX_RET, 0, 0, 0)) == NONE) {
            return false;
        }
        wordsym *w = vec_push(c, &c->words, sizeof(wordsym));
        if (!w)
            return false;
        __builtin_memset(w, 0, sizeof *w);
        if (c->eval)
            w->sig = c->eval_sig;
        w->name = cname(LOAD_WORD);
        w->module = c->module;
        w->entry = im_pc(im);
        // a line of a session gives results: their registers count even when only constants
        // were left (`1 "a" drop` leaves 1 without using a register before the return)
        if (!finish_word(c, top, c->words.n - 1) || !append_code(c, im, top))
            return false;
    }
    return true;
}

// Writes the container of this load into the arena and reports where it is: what the program
// gains (the words, globals, imports, constants, code, strings, line and local records of this
// load), numbered on from the program so far, whose counts the head carries (RFC-0024).
static bool serialize(comp *c, const image *im, uint8_t **out, size_t *out_len) {
    const pinax_state *st = c->st;
    const pnx_head     base = st->head ? *st->head : (pnx_head){0};
    // line records: one wherever the line changes in the new code
    vec runs = {0};
    for (uint32_t k = 0, line = 0; k < im->code.n; ++k) {
        const uint32_t here = ((const uint32_t *)im->lines.ptr)[k];
        if (k == 0 || here != line) {
            pnx_linerec *rec = vec_push(c, &runs, sizeof(pnx_linerec));
            if (!rec)
                return false;
            *rec = (pnx_linerec){im->base + k, here};
            line = here;
        }
        const uint32_t op = ((const uint32_t *)im->code.ptr)[k] & 0xffu;
        if (pnx_ops_info[op].second) // its second word is no instruction
            ++k;
    }
    const pnx_head head = {
        .magic = {'P', 'N', 'X', 'B'},
        .version = PNX_CONTAINER_VERSION,
        .order = PNX_ORDER_MARK,
        .n_words = c->words.n - base.n_words,
        .n_globals = c->globals.n - base.n_globals,
        .n_imports = c->imports.n - base.n_imports,
        .n_iconst = c->iconst.n,
        .n_sconst = c->sconst.n,
        .n_code = im->code.n,
        .n_strbytes = c->strbytes.n,
        .n_lines = runs.n,
        .n_locals = c->localrecs.n,
        .n_errs = c->errs.n,
        .base_words = base.n_words,
        .base_globals = base.n_globals,
        .base_imports = base.n_imports,
        .base_iconst = base.n_iconst,
        .base_sconst = base.n_sconst,
        .base_code = base.n_code,
        .base_strbytes = base.n_strbytes,
        .base_lines = base.n_lines,
        .base_locals = base.n_locals,
        .redefine_old = c->redefine_old,
        .redefine_new = c->redefine_new,
        .base_errs = base.n_errs,
    };
    const size_t len = sizeof head + (size_t)head.n_words * sizeof(pnx_wordrec) +
                       (size_t)head.n_globals * sizeof(pnx_globalrec) +
                       (size_t)head.n_imports * sizeof(pnx_importrec) + (size_t)head.n_iconst * 8 +
                       (size_t)head.n_sconst * sizeof(pnx_sconst) + (size_t)head.n_code * 4 + head.n_strbytes +
                       (size_t)head.n_lines * sizeof(pnx_linerec) + (size_t)head.n_locals * sizeof(pnx_localrec) +
                       (size_t)head.n_errs * sizeof(pnx_sconst);
    uint8_t *p = arena_alloc(c, len);
    if (!p)
        return false;
    *out = p;
    *out_len = len;
    __builtin_memcpy(p, &head, sizeof head);
    p += sizeof head;
    for (uint32_t k = base.n_words; k < c->words.n; ++k) {
        const wordsym *w = (const wordsym *)c->words.ptr + k;
        const uint32_t next = k + 1 < c->words.n ? ((const wordsym *)c->words.ptr + k + 1)->entry : im_pc(im);
        pnx_wordrec rec = {.entry = w->entry, .length = next - w->entry, .int_cells = w->cells[0], .str_cells = w->cells[1],
                           .counted = 1, .fails = w->sig.fails, .module = (uint8_t)w->module,
                           .reserved = c->renames && k == c->redefine_new ? PNX_WORD_TAKES_NAME : 0};
        uint32_t in[2], out[2];
        count_sig(&w->sig, in, out);
        rec.int_args = (uint8_t)in[0];
        rec.str_args = (uint8_t)in[1];
        rec.int_results = (uint8_t)out[0];
        rec.str_results = (uint8_t)out[1];
        put_text(rec.name, sizeof rec.name, w->name);
        if (!sig_text(c, &w->sig, rec.signature, sizeof rec.signature)) {
            if (!name_is(w->name, LOAD_WORD)) // a line of a session may take and leave 16 values each
                return syntax(c, "the signature is longer than 71 bytes");
            __builtin_memcpy(rec.signature, "(session)", sizeof "(session)");
        }
        __builtin_memcpy(p, &rec, sizeof rec);
        p += sizeof rec;
    }
    for (uint32_t k = base.n_globals; k < c->globals.n; ++k) {
        const globalsym *g = (const globalsym *)c->globals.ptr + k;
        pnx_globalrec rec = {.kind = g->kind == GK_ARRAY ? PNX_G_ARRAY : g->kind == GK_LIST ? PNX_G_LIST : PNX_G_INT,
                             .elem_bytes = 8,
                             .capacity = g->kind == GK_SCALAR ? 1 : g->capacity};
        if (g->kind != GK_SCALAR && g->record == NONE && !g->strcap && is_narrow(g->type)) { // cells at the width (RFC-0025)
            const uint32_t width = g->type - TY_NARROW;
            rec.elem_bytes = pnx_width_bytes_of(width);
            rec.reserved = (width + 1) << 8;
        }
        if (g->record != NONE) {
            rec.kind = g->kind == GK_ARRAY ? PNX_G_TABLE : g->kind == GK_POOL ? PNX_G_POOL : PNX_G_ROWS;
            rec.elem_bytes = ((const record *)c->records.ptr + g->record)->size;
        } else if (g->kind == GK_TASKS) {
            rec.kind = PNX_G_TASKS;
            rec.elem_bytes = g->table; // the call depth
            rec.reserved = g->key;     // the bytes of the region
            if (g->turns)
                rec.reserved |= PNX_TASKS_TURNS;
        } else if (g->kind == GK_QUEUE) {
            rec.kind = PNX_G_QUEUE;
        } else if (g->strcap) { // text cells are rows of one length byte and N bytes
            rec.kind = g->kind == GK_LIST ? PNX_G_ROWS : PNX_G_TABLE;
            rec.elem_bytes = (uint32_t)g->strcap + 1;
        } else if (g->kind == GK_BUFFER) {
            rec.kind = PNX_G_BUFFER;
        } else if (g->kind == GK_INDEX) {
            const field *key = (const field *)c->fields.ptr + g->key;
            rec.kind = PNX_G_INDEX;
            rec.elem_bytes = PNX_FIELD(g->table, key->offset, key->extra);
            rec.reserved = key->is_str;
        }
        put_text(rec.name, sizeof rec.name, g->name);
        if (g->record != NONE) {
            put_text(rec.type, sizeof rec.type, ((const record *)c->records.ptr + g->record)->name);
        } else if (g->strcap) {
            uint8_t digits[24];
            const uint32_t n = pnx_format_int(g->strcap, digits);
            __builtin_memcpy(rec.type, "str(", 4);
            __builtin_memcpy(rec.type + 4, digits, n);
            rec.type[4 + n] = ')';
        } else if (g->kind == GK_BUFFER) {
            put_text(rec.type, sizeof rec.type, cname("buffer"));
        } else if (g->kind == GK_TASKS) {
            put_text(rec.type, sizeof rec.type, cname("tasks"));
            if (g->turns)
                __builtin_memcpy(rec.type + 16, &g->turns, sizeof g->turns);
        } else if (g->kind != GK_INDEX) {
            put_text(rec.type, sizeof rec.type, type_name(c, g->type));
        }
        if (g->bound)
            rec.reserved |= 2; // meant to be bound by the host
        if (g->shared)
            rec.reserved |= 4; // given by pinax_share(); beside an index's key kind
        if (g->work)
            rec.reserved = PNX_GLOBAL_WORK; // the work area of the sorts: 8-byte cells, no width
        __builtin_memcpy(p, &rec, sizeof rec);
        p += sizeof rec;
    }
    for (uint32_t k = base.n_imports; k < c->imports.n; ++k) {
        const pnx_host *h = &c->st->hosts[((const uint32_t *)c->imports.ptr)[k]];
        pnx_importrec rec = {0};
        __builtin_memcpy(rec.module, h->module, sizeof rec.module);
        __builtin_memcpy(rec.name, h->name, sizeof rec.name);
        __builtin_memcpy(rec.signature, h->signature, sizeof rec.signature);
        __builtin_memcpy(p, &rec, sizeof rec);
        p += sizeof rec;
    }
    if (head.n_iconst)
        __builtin_memcpy(p, c->iconst.ptr, (size_t)head.n_iconst * 8);
    p += (size_t)head.n_iconst * 8;
    if (head.n_sconst)
        __builtin_memcpy(p, c->sconst.ptr, (size_t)head.n_sconst * sizeof(pnx_sconst));
    p += (size_t)head.n_sconst * sizeof(pnx_sconst);
    if (head.n_code) { // forward words are of this load alone: only its code holds calls to patch
        patch_forward_calls(c, im->code.ptr, head.n_code);
        __builtin_memcpy(p, im->code.ptr, (size_t)head.n_code * 4);
    }
    p += (size_t)head.n_code * 4;
    if (head.n_strbytes)
        __builtin_memcpy(p, c->strbytes.ptr, head.n_strbytes);
    p += head.n_strbytes;
    if (head.n_lines)
        __builtin_memcpy(p, runs.ptr, (size_t)head.n_lines * sizeof(pnx_linerec));
    p += (size_t)head.n_lines * sizeof(pnx_linerec);
    // local records of this load; those of a redefined body belong to the word that keeps its
    // number, since the loader gives that word the new code
    for (uint32_t k = 0; k < head.n_locals; ++k, p += sizeof(pnx_localrec)) {
        pnx_localrec rec = ((const pnx_localrec *)c->localrecs.ptr)[k];
        if (c->redefine_new != NONE && !c->renames && rec.word == c->redefine_new)
            rec.word = c->redefine_old;
        __builtin_memcpy(p, &rec, sizeof rec);
    }
    if (head.n_errs)
        __builtin_memcpy(p, c->errs.ptr, (size_t)head.n_errs * sizeof(pnx_sconst));
    return true;
}
