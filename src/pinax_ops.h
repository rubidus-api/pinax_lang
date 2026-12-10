// pinax_ops.h - what each instruction does (RFC-0013 J2).
//
// One function per instruction, all with the same parameters: the state, the two register
// windows, the instruction word and its second word (0 when it has none). The dispatch loop in
// pinax_vm.c only fetches, calls and steers. Instructions that move the program counter or the
// windows themselves (calls, returns, CHECK) are in the loop, because that is the part a later
// tier replaces; conditional jumps are predicates here and the loop adds the offset.
//
// Result of a pnx_op_ function:
//     PNX_R_OK      done
//     PNX_R_FAILED  the operation failed (state->fail is set), or the sequence is used up:
//                   the word after the instruction runs instead of being skipped
//     otherwise     a pinax_err: a fault, the run ends
#ifndef PINAX_OPS_H
#define PINAX_OPS_H

#include "pinax_internal.h"

#include <stdckdint.h>

#define PNX_R_OK 0
#define PNX_R_FAILED (-1)

#define OP_A(w) (((w) >> 8) & 0xffu)
#define OP_B(w) (((w) >> 16) & 0xffu)
#define OP_C(w) ((w) >> 24)
#define OP_BX(w) ((w) >> 16)
#define OP_SBX(w) ((int32_t)(int16_t)((w) >> 16))
#define OP_SB(w) ((int32_t)(int8_t)(((w) >> 16) & 0xffu))
#define OP_SC(w) ((int32_t)(int8_t)((w) >> 24))
#define OP_SAX(w) ((int32_t)(w) >> 8)

// Forced inline: left to its own judgement the compiler stops inlining into the large dispatch
// function and the hot instructions become calls.
#if defined(__GNUC__)
#define PNX_INLINE static inline __attribute__((always_inline))
#else
#define PNX_INLINE static inline
#endif

// The instructions that name a global in C (AGET, ROW, BPUT, IXGET, ...) read its number from
// `x`: the dispatch gives C for the narrow form and the second word for the wide one (AGETW).
// A collection reached through a reference (RFC-0018) is named by PNX_GSELECTED (in a field,
// PNX_FSELECTED): the global that the GSEL right before chose.
#define PNX_GX(st, i) ((i) == PNX_GSELECTED ? (st)->gsel : (i))
#define PNX_GF(st, x) (((x) & 0xfffu) == PNX_FSELECTED ? (st)->gsel : (x) & 0xfffu)
#define PNX_OP(name)                                                                               \
    PNX_INLINE int pnx_op_##name([[maybe_unused]] pinax_state *st, [[maybe_unused]] int64_t *R, \
                                    [[maybe_unused]] pnx_scell *S, [[maybe_unused]] uint32_t w,    \
                                    [[maybe_unused]] uint32_t x)
#define PNX_COND(name)                                                                             \
    PNX_INLINE bool pnx_cond_##name([[maybe_unused]] const pinax_state *st,                     \
                                       [[maybe_unused]] const int64_t *R,                          \
                                       [[maybe_unused]] const pnx_scell *S, uint32_t w)

// CALL and CALLR once the word is known: the callee's window above the caller's, the caller's frame
// pushed (it goes on at `back`), the peaks counted. Shared by the interpreter and exported code (RFC-0028).
PNX_INLINE int pnx_enter_word(pinax_state *st, const pnx_wordrec *callee, uint32_t w, uint32_t back, uint32_t *ibase,
                              uint32_t *sbase, uint32_t *depth) {
    const uint32_t new_ibase = *ibase + OP_A(w), new_sbase = *sbase + OP_B(w);
    if (*depth >= st->depth_max || new_ibase + callee->int_cells > st->int_slots ||
        new_sbase + callee->str_cells > st->str_slots)
        return PINAX_ERR_DEPTH;
    st->ctrl[(*depth)++] = (pnx_frame){back, *ibase, *sbase, 0};
    if (*depth > st->depth_peak)
        st->depth_peak = *depth;
    if (new_ibase + callee->int_cells > st->int_peak)
        st->int_peak = new_ibase + callee->int_cells;
    if (new_sbase + callee->str_cells > st->str_peak)
        st->str_peak = new_sbase + callee->str_cells;
    *ibase = new_ibase;
    *sbase = new_sbase;
    return PNX_R_OK;
}

// TCALL: the callee takes the caller's window; it must fit.
PNX_INLINE int pnx_tail_word(pinax_state *st, const pnx_wordrec *callee, uint32_t ibase, uint32_t sbase) {
    if (ibase + callee->int_cells > st->int_slots || sbase + callee->str_cells > st->str_slots)
        return PINAX_ERR_DEPTH;
    if (ibase + callee->int_cells > st->int_peak)
        st->int_peak = ibase + callee->int_cells;
    if (sbase + callee->str_cells > st->str_peak)
        st->str_peak = sbase + callee->str_cells;
    return PNX_R_OK;
}

// How the interpreter runs each instruction that is one call of its function (RFC-0028): RUN calls
// pnx_op_NAME and faults on a result other than 0; RUN2 also takes the second word; RUNG names a global
// in C (NAME) or in the second word (NAMEW); RUNF, RUNFG and RUNF2 can fail, and skip the failure word
// that follows on success; RUNJ is a compare and branch by pnx_cond_NAME. pinax_exec.h expands it into
// the interpreter's cases and pinax_export.c into what it writes, so the two cannot differ.
#define PNX_RUN_KINDS(X) \
    X(RUN, MOVI) \
    X(RUN, TTAG) \
    X(RUN, MOVS) \
    X(RUN, LOADI) \
    X(RUN, LOADK) \
    X(RUN, LOADKS) \
    X(RUN, ADD) \
    X(RUN, SUB) \
    X(RUN, MUL) \
    X(RUN, DIV) \
    X(RUN, MOD) \
    X(RUN, NEG) \
    X(RUN, ADDI) \
    X(RUN, MULI) \
    X(RUN, DIVI) \
    X(RUN, MODI) \
    X(RUN, ANDI) \
    X(RUN, ORI) \
    X(RUN, XORI) \
    X(RUN, SHLI) \
    X(RUN, SHRI) \
    X(RUN, USHRI) \
    X(RUN, WMULI) \
    X(RUN, DRESC) \
    X(RUN, WADD) \
    X(RUN, WSUB) \
    X(RUN, WMUL) \
    X(RUN, AND) \
    X(RUN, OR) \
    X(RUN, XOR) \
    X(RUN, SHL) \
    X(RUN, SHR) \
    X(RUN, USHR) \
    X(RUNJ, JEQ) \
    X(RUNJ, JNE) \
    X(RUNJ, JLT) \
    X(RUNJ, JLE) \
    X(RUNJ, JEQI) \
    X(RUNJ, JNEI) \
    X(RUNJ, JLTI) \
    X(RUNJ, JGEI) \
    X(RUNJF, JEQF) \
    X(RUNJF, JNEF) \
    X(RUNJF, JLTF) \
    X(RUNJF, JLEF) \
    X(RUNJF, JEQIF) \
    X(RUNJF, JNEIF) \
    X(RUNJF, JLTIF) \
    X(RUNJF, JGEIF) \
    X(RUN, GETG) \
    X(RUN, SETG) \
    X(RUNG, AGET) \
    X(RUNG, ASET) \
    X(RUNG, ROW) \
    X(RUN2, FGET) \
    X(RUN2, FSET) \
    X(RUN2, FGETS) \
    X(RUN2, FSETS) \
    X(RUN, SLEN) \
    X(RUN, SBYTE) \
    X(RUNJ, JSEQ) \
    X(RUNF, SNEXT) \
    X(RUN, SCUT) \
    X(RUNF, TOINT) \
    X(RUN, BCLEAR) \
    X(RUNFG, BPUT) \
    X(RUNFG, BPUTS) \
    X(RUN, BVIEW) \
    X(RUNF, SGET) \
    X(RUNF, SGETS) \
    X(RUNJ, JSNE) \
    X(RUN, GETFAIL) \
    X(RUN, RMARK) \
    X(RUN, RCATS) \
    X(RUN, RCATI) \
    X(RUN, RCATB) \
    X(RUN, RCATD) \
    X(RUN, ARGHEAD) \
    X(RUN, ARGPUTI) \
    X(RUN, ARGPUTD) \
    X(RUN, ARGPUTS) \
    X(RUN, RCATA) \
    X(RUNF, STODEC) \
    X(RUN, SORT) \
    X(RUN2, SORTBY) \
    X(RUN2, LMOD) \
    X(RUN, GLEN) \
    X(RUN, GCLEAR) \
    X(RUN, GCAP) \
    X(RUN, BARRIER) \
    X(RUNF, LPUSH) \
    X(RUNF, LPOP) \
    X(RUNF, LPUSHS) \
    X(RUNF, LPOPS) \
    X(RUNF2, LCOPYR) \
    X(RUNF, SFIND) \
    X(RUNF, SWORD) \
    X(RUN, ERRTEXT) \
    X(RUNF, ADDROW) \
    X(RUNF, BCAT) \
    X(RUNF, BCATI) \
    X(RUN, STAKE) \
    X(RUN, SSKIP) \
    X(RUN, STAKEL) \
    X(RUN, SSKIPL) \
    X(RUN, SPRE) \
    X(RUN, SSUF) \
    X(RUN, SHAS) \
    X(RUNFG, IXGET) \
    X(RUNFG, IXGETS) \
    X(RUNF, IXPUT) \
    X(RUN, IXDEL) \
    X(RUNG, IXHAS) \
    X(RUNG, IXHASS) \
    X(RUNF, IXPUTO) \
    X(RUNF2, POOLNX) \
    X(RUN2, SHEET) \
    X(RUNF2, SHEETF) \
    X(RUN2, SHEETR) \
    X(RUNF2, SHEETRF) \
    X(RUN, TXT) \
    X(RUNF, TXTF) \
    X(RUN2, TXTW) \
    X(RUNF2, TXTWF) \
    X(RUN2, SREPL) \
    X(RUNF, QPUT) \
    X(RUNF, QTAKE) \
    X(RUNF, QPEEK) \
    X(RUNF, PALLOC) \
    X(RUN, PFREE) \
    X(RUNG, PALIVE) \
    X(RUN, SETFAIL) \
    X(RUN, RTOP) \
    X(RUN, RCUT) \
    X(RUN, RFREE) \
    X(RUN, SCUTS) \
    X(RUNF, SCUTSF) \
    X(RUN, STRIM) \
    X(RUNF, SLINE) \
    X(RUNF, SNEXTS) \
    X(RUNF, SFINDL) \
    X(RUN, SCMP) \
    X(RUN, RCATX) \
    X(RUN, RCATW) \
    X(RUN, RCATU) \
    X(RUN, RCATUW) \
    X(RUN, RCATXW) \
    X(RUN, RPADL) \
    X(RUN, RPADR) \
    X(RUN, SUTF) \
    X(RUNF, TOINTB) \
    X(RUN, SSPAN) \
    X(RUNF, SCHAR) \
    X(RUN, RCASE) \
    X(RUN, RREP) \
    X(RUN, SHASH) \
    X(RUNF, PMATCH) \
    X(RUN, PCAP) \
    X(RUNF, PNEXT) \
    X(RUN2, PREPL) \
    X(RUNF, XMATCH) \
    X(RUNF, XCUT) \
    X(RUNF2, XNEXT) \
    X(RUNF2, XSPLIT) \
    X(RUN, XCAPI) \
    X(RUNF2, XSTEP) \
    X(RUN2, XREPL) \
    X(RUNF, XCOMP) \
    X(RUNFG, BENC) \
    X(RUN, BTRUNC) \
    X(RUNF, FITW) \
    X(RUN2, NARITH) \
    X(RUNF2, NCHK) \
    X(RUN2, NUN) \
    X(RUN2, FLOP) \
    X(RUN2, FLUN) \
    X(RUNF, JNEXT) \
    X(RUNF, JSKIP) \
    X(RUNFG, JPUTI) \
    X(RUNFG, JPUTS) \
    X(RUNF, CNEXT) \
    X(RUNFG, CPUTS) \
    X(RUNFG, CPUTI) \
    X(RUN, VLEN) \
    X(RUN, SATADD) \
    X(RUN, SATSUB) \
    X(RUN, SATMUL) \
    X(RUN, UDIV) \
    X(RUN, UMOD) \
    X(RUN, ROTL) \
    X(RUN, ROTR) \
    X(RUN, MULHI) \
    X(RUN, UMULHI) \
    X(RUN, FDIV) \
    X(RUN, FMOD) \
    X(RUN, ULT) \
    X(RUN, ULE) \
    X(RUN, ABS) \
    X(RUN, BNOT) \
    X(RUN, POPC) \
    X(RUN, CLZ) \
    X(RUN, CTZ) \
    X(RUN, BSWAP) \
    X(RUNF, CHKADD) \
    X(RUNF, CHKSUB) \
    X(RUNF, CHKMUL) \
    X(RUNF, CHKDIV)

static const uint8_t pnx_width_bytes[PNX_W_COUNT] = {1, 2, 4, 8, 1, 2, 4};

PNX_INLINE int64_t pnx_load_width(const uint8_t *p, uint32_t width) {
    switch (width) {
    case PNX_W_U8: return *p;
    case PNX_W_U16: { uint16_t v; __builtin_memcpy(&v, p, 2); return v; }
    case PNX_W_U32: { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
    case PNX_W_I8: return (int8_t)*p;
    case PNX_W_I16: { int16_t v; __builtin_memcpy(&v, p, 2); return v; }
    case PNX_W_I32: { int32_t v; __builtin_memcpy(&v, p, 4); return v; }
    default: { int64_t v; __builtin_memcpy(&v, p, 8); return v; }
    }
}

// The low bits of `v` at a width, extended as the type is (RFC-0025): what wrap_add and low_u8 give.
PNX_INLINE int64_t pnx_wrap_width(int64_t v, uint32_t width) {
    switch (width) {
    case PNX_W_U8: return (uint8_t)v;
    case PNX_W_U16: return (uint16_t)v;
    case PNX_W_U32: return (uint32_t)v;
    case PNX_W_I8: return (int8_t)(uint8_t)v;
    case PNX_W_I16: return (int16_t)(uint16_t)v;
    case PNX_W_I32: return (int32_t)(uint32_t)v;
    default: return v;
    }
}
PNX_INLINE int64_t pnx_width_min(uint32_t width) {
    return width == PNX_W_I8 ? INT8_MIN : width == PNX_W_I16 ? INT16_MIN : width == PNX_W_I32 ? INT32_MIN : 0;
}
PNX_INLINE int64_t pnx_width_max(uint32_t width) {
    switch (width) {
    case PNX_W_U8: return UINT8_MAX;
    case PNX_W_U16: return UINT16_MAX;
    case PNX_W_U32: return UINT32_MAX;
    case PNX_W_I8: return INT8_MAX;
    case PNX_W_I16: return INT16_MAX;
    case PNX_W_I32: return INT32_MAX;
    default: return -1; // u64: all bits
    }
}
PNX_INLINE bool pnx_fits_width(int64_t v, uint32_t width) {
    switch (width) {
    case PNX_W_U8: return v >= 0 && v <= UINT8_MAX;
    case PNX_W_U16: return v >= 0 && v <= UINT16_MAX;
    case PNX_W_U32: return v >= 0 && v <= UINT32_MAX;
    case PNX_W_I8: return v >= INT8_MIN && v <= INT8_MAX;
    case PNX_W_I16: return v >= INT16_MIN && v <= INT16_MAX;
    case PNX_W_I32: return v >= INT32_MIN && v <= INT32_MAX;
    default: return true;
    }
}

PNX_INLINE const uint8_t *pnx_view_bytes(const pinax_state *st, pnx_scell cell) {
    return st->segment[cell.segment] + cell.offset;
}

PNX_INLINE uint64_t pnx_buffer_len(const pnx_global *g) {
    uint64_t len;
    __builtin_memcpy(&len, g->ptr, 8);
    return len;
}

// The row number (from 0) a row value names in table `g`, checked. A row is its number plus
// one; "no row" (0) wraps and is out of range. A row of a pool also carries the generation of
// its slot, which must still be the slot's.
PNX_INLINE int pnx_row_of(const pnx_global *g, int64_t value, uint64_t *row) {
    const uint64_t v = (uint64_t)value;
    if (g->kind == PNX_G_POOL) {
        const uint32_t slot = (uint32_t)v - 1;
        uint32_t generation;
        if (slot >= g->capacity)
            return PINAX_ERR_RANGE;
        __builtin_memcpy(&generation, g->ptr + (size_t)g->capacity * g->elem_bytes + (size_t)slot * 8, 4);
        if (generation != (uint32_t)(v >> 32))
            return PINAX_ERR_STALE;
        *row = slot;
        return PNX_R_OK;
    }
    *row = v - 1;
    return *row >= g->length ? PINAX_ERR_RANGE : PNX_R_OK;
}

// ---- moving -----------------------------------------------------------------------------

PNX_OP(MOVI) { R[OP_A(w)] = R[OP_B(w)]; return PNX_R_OK; }
PNX_OP(TTAG) { // RFC-0029 P-L6
    if (st->task)
        st->task->tag = R[OP_A(w)];
    return PNX_R_OK;
}
PNX_OP(MOVS) { S[OP_A(w)] = S[OP_B(w)]; return PNX_R_OK; }
PNX_OP(LOADI) { R[OP_A(w)] = OP_SBX(w); return PNX_R_OK; }
PNX_OP(LOADK) { R[OP_A(w)] = st->iconst[OP_BX(w)]; return PNX_R_OK; }
PNX_OP(LOADKS) {
    const pnx_sconst k = st->sconst[OP_BX(w)];
    S[OP_A(w)] = (pnx_scell){PNX_SEG_CONST, k.length, k.offset};
    return PNX_R_OK;
}

// ---- integers ---------------------------------------------------------------------------

PNX_OP(ADD) { return ckd_add(&R[OP_A(w)], R[OP_B(w)], R[OP_C(w)]) ? PINAX_ERR_OVERFLOW : PNX_R_OK; }
PNX_OP(SUB) { return ckd_sub(&R[OP_A(w)], R[OP_B(w)], R[OP_C(w)]) ? PINAX_ERR_OVERFLOW : PNX_R_OK; }
PNX_OP(MUL) { return ckd_mul(&R[OP_A(w)], R[OP_B(w)], R[OP_C(w)]) ? PINAX_ERR_OVERFLOW : PNX_R_OK; }
PNX_OP(DIV) {
    const int64_t a = R[OP_B(w)], b = R[OP_C(w)];
    if (b == 0)
        return PINAX_ERR_DIV_ZERO;
    if (a == INT64_MIN && b == -1)
        return PINAX_ERR_OVERFLOW;
    R[OP_A(w)] = a / b;
    return PNX_R_OK;
}
PNX_OP(MOD) {
    const int64_t a = R[OP_B(w)], b = R[OP_C(w)];
    if (b == 0)
        return PINAX_ERR_DIV_ZERO;
    R[OP_A(w)] = b == -1 ? 0 : a % b;
    return PNX_R_OK;
}
PNX_OP(NEG) { return ckd_sub(&R[OP_A(w)], (int64_t)0, R[OP_B(w)]) ? PINAX_ERR_OVERFLOW : PNX_R_OK; }
PNX_OP(ADDI) {
    return ckd_add(&R[OP_A(w)], R[OP_B(w)], (int64_t)OP_SC(w)) ? PINAX_ERR_OVERFLOW : PNX_R_OK;
}
PNX_OP(MULI) { return ckd_mul(&R[OP_A(w)], R[OP_B(w)], (int64_t)OP_SC(w)) ? PINAX_ERR_OVERFLOW : PNX_R_OK; }
PNX_OP(DIVI) { // the compiler gives no 0; -1 would overflow at INT64_MIN
    const int64_t a = R[OP_B(w)], b = OP_SC(w);
    if (b == 0)
        return PINAX_ERR_DIV_ZERO;
    if (a == INT64_MIN && b == -1)
        return PINAX_ERR_OVERFLOW;
    R[OP_A(w)] = a / b;
    return PNX_R_OK;
}
PNX_OP(MODI) {
    const int64_t a = R[OP_B(w)], b = OP_SC(w);
    if (b == 0)
        return PINAX_ERR_DIV_ZERO;
    R[OP_A(w)] = b == -1 ? 0 : a % b;
    return PNX_R_OK;
}
PNX_OP(ANDI) { R[OP_A(w)] = R[OP_B(w)] & (int64_t)OP_SC(w); return PNX_R_OK; }
PNX_OP(ORI) { R[OP_A(w)] = R[OP_B(w)] | (int64_t)OP_SC(w); return PNX_R_OK; }
PNX_OP(XORI) { R[OP_A(w)] = R[OP_B(w)] ^ (int64_t)OP_SC(w); return PNX_R_OK; }
PNX_OP(SHLI) { R[OP_A(w)] = (int64_t)((uint64_t)R[OP_B(w)] << (OP_SC(w) & 63)); return PNX_R_OK; }
PNX_OP(SHRI) { R[OP_A(w)] = R[OP_B(w)] >> (OP_SC(w) & 63); return PNX_R_OK; }
PNX_OP(USHRI) { R[OP_A(w)] = (int64_t)((uint64_t)R[OP_B(w)] >> (OP_SC(w) & 63)); return PNX_R_OK; }
PNX_OP(WMULI) { R[OP_A(w)] = (int64_t)((uint64_t)R[OP_B(w)] * (uint64_t)(int64_t)OP_SC(w)); return PNX_R_OK; }
PNX_OP(WADD) { R[OP_A(w)] = (int64_t)((uint64_t)R[OP_B(w)] + (uint64_t)R[OP_C(w)]); return PNX_R_OK; }
PNX_OP(WSUB) { R[OP_A(w)] = (int64_t)((uint64_t)R[OP_B(w)] - (uint64_t)R[OP_C(w)]); return PNX_R_OK; }
PNX_OP(WMUL) { R[OP_A(w)] = (int64_t)((uint64_t)R[OP_B(w)] * (uint64_t)R[OP_C(w)]); return PNX_R_OK; }
PNX_OP(AND) { R[OP_A(w)] = R[OP_B(w)] & R[OP_C(w)]; return PNX_R_OK; }
PNX_OP(OR) { R[OP_A(w)] = R[OP_B(w)] | R[OP_C(w)]; return PNX_R_OK; }
PNX_OP(XOR) { R[OP_A(w)] = R[OP_B(w)] ^ R[OP_C(w)]; return PNX_R_OK; }
PNX_OP(SHL) { R[OP_A(w)] = (int64_t)((uint64_t)R[OP_B(w)] << (R[OP_C(w)] & 63)); return PNX_R_OK; }
PNX_OP(SHR) { R[OP_A(w)] = R[OP_B(w)] >> (R[OP_C(w)] & 63); return PNX_R_OK; }
PNX_OP(USHR) { R[OP_A(w)] = (int64_t)((uint64_t)R[OP_B(w)] >> (R[OP_C(w)] & 63)); return PNX_R_OK; }

// ---- conditions of the compare-and-branch instructions -------------------------------------

PNX_COND(JEQ) { return R[OP_A(w)] == R[OP_B(w)]; }
PNX_COND(JNE) { return R[OP_A(w)] != R[OP_B(w)]; }
PNX_COND(JLT) { return R[OP_A(w)] < R[OP_B(w)]; }
PNX_COND(JLE) { return R[OP_A(w)] <= R[OP_B(w)]; }
PNX_COND(JEQI) { return R[OP_A(w)] == OP_SB(w); }
PNX_COND(JNEI) { return R[OP_A(w)] != OP_SB(w); }
PNX_COND(JLTI) { return R[OP_A(w)] < OP_SB(w); }
PNX_COND(JGEI) { return R[OP_A(w)] >= OP_SB(w); }
// the far forms: the same compare, the offset in the word that follows (PNX_X_JUMP)
PNX_COND(JEQF) { return R[OP_A(w)] == R[OP_B(w)]; }
PNX_COND(JNEF) { return R[OP_A(w)] != R[OP_B(w)]; }
PNX_COND(JLTF) { return R[OP_A(w)] < R[OP_B(w)]; }
PNX_COND(JLEF) { return R[OP_A(w)] <= R[OP_B(w)]; }
PNX_COND(JEQIF) { return R[OP_A(w)] == OP_SB(w); }
PNX_COND(JNEIF) { return R[OP_A(w)] != OP_SB(w); }
PNX_COND(JLTIF) { return R[OP_A(w)] < OP_SB(w); }
PNX_COND(JGEIF) { return R[OP_A(w)] >= OP_SB(w); }
PNX_COND(JSNE) {
    const pnx_scell a = S[OP_A(w)], b = S[OP_B(w)];
    return !(a.length == b.length &&
             (a.length == 0 || __builtin_memcmp(pnx_view_bytes(st, a), pnx_view_bytes(st, b), a.length) == 0));
}
PNX_COND(JSEQ) {
    const pnx_scell a = S[OP_A(w)], b = S[OP_B(w)];
    return a.length == b.length &&
           (a.length == 0 || __builtin_memcmp(pnx_view_bytes(st, a), pnx_view_bytes(st, b), a.length) == 0);
}

// ---- globals, arrays, records -----------------------------------------------------------

PNX_OP(GETG) { __builtin_memcpy(&R[OP_A(w)], st->globals[PNX_GX(st, OP_BX(w))].ptr, 8); return PNX_R_OK; }
PNX_OP(SETG) { __builtin_memcpy(st->globals[PNX_GX(st, OP_BX(w))].ptr, &R[OP_A(w)], 8); return PNX_R_OK; }
// A cell of an array, list or queue of values: elem_bytes wide, read and written at the width
// (RFC-0025: a narrow type's cells are its bytes; an int, bool, err or dec(N) cell is 8).
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "narrow cells are stored as the low bytes of the value");
PNX_INLINE int64_t pnx_cell_get(const pnx_global *g, uint64_t index) {
    return pnx_load_width(g->ptr + index * g->elem_bytes, g->width);
}
PNX_INLINE void pnx_cell_put(const pnx_global *g, uint64_t index, int64_t value) {
    __builtin_memcpy(g->ptr + index * g->elem_bytes, &value, g->elem_bytes); // little-endian: the low bytes
}
PNX_OP(AGET) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const uint64_t index = (uint64_t)R[OP_B(w)];
    if (index >= g->length)
        return PINAX_ERR_RANGE;
    R[OP_A(w)] = pnx_cell_get(g, index);
    return PNX_R_OK;
}
PNX_OP(ASET) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const uint64_t index = (uint64_t)R[OP_B(w)];
    if (index >= g->length)
        return PINAX_ERR_RANGE;
    pnx_cell_put(g, index, R[OP_A(w)]);
    return PNX_R_OK;
}
PNX_OP(ROW) {
    const uint64_t index = (uint64_t)R[OP_B(w)];
    if (index >= st->globals[PNX_GX(st, x)].length)
        return PINAX_ERR_RANGE;
    R[OP_A(w)] = (int64_t)index + 1;
    return PNX_R_OK;
}
PNX_OP(FGET) {
    const pnx_global *g = &st->globals[PNX_GF(st, x)];
    uint64_t row;
    const int bad = pnx_row_of(g, R[OP_B(w)], &row);
    if (bad)
        return bad;
    R[OP_A(w)] = pnx_load_width(g->ptr + row * g->elem_bytes + ((x >> 12) & 0xfffu), x >> 24);
    return PNX_R_OK;
}
PNX_OP(FSET) {
    const pnx_global *g = &st->globals[PNX_GF(st, x)];
    const int64_t value = R[OP_A(w)];
    uint64_t row;
    const int bad = pnx_row_of(g, R[OP_B(w)], &row);
    if (bad)
        return bad;
    if (!pnx_fits_width(value, x >> 24))
        return PINAX_ERR_OVERFLOW;
    __builtin_memcpy(g->ptr + row * g->elem_bytes + ((x >> 12) & 0xfffu), &value, pnx_width_bytes[x >> 24]);
    return PNX_R_OK;
}
PNX_OP(FGETS) {
    const pnx_global *g = &st->globals[PNX_GF(st, x)];
    uint64_t row;
    const int bad = pnx_row_of(g, R[OP_B(w)], &row);
    if (bad)
        return bad;
    const uint8_t *field = g->ptr + row * g->elem_bytes + ((x >> 12) & 0xfffu);
    // never more than N: a shared table may come from a file another process wrote
    const uint32_t length = field[0] <= (x >> 24) ? field[0] : x >> 24;
    S[OP_A(w)] = (pnx_scell){PNX_SEG_GLOBAL, length, (uint64_t)(field + 1 - st->segment[PNX_SEG_GLOBAL])};
    return PNX_R_OK;
}
PNX_OP(FSETS) {
    const pnx_global *g = &st->globals[PNX_GF(st, x)];
    const pnx_scell value = S[OP_A(w)];
    uint64_t row;
    const int bad = pnx_row_of(g, R[OP_B(w)], &row);
    if (bad)
        return bad;
    if (value.length > (x >> 24))
        return PINAX_ERR_RANGE;
    uint8_t *field = g->ptr + row * g->elem_bytes + ((x >> 12) & 0xfffu);
    field[0] = (uint8_t)value.length;
    __builtin_memmove(field + 1, pnx_view_bytes(st, value), value.length);
    return PNX_R_OK;
}

// RFC-0028 P3 (RFC-0023 P2): the instructions whose check the loader proved cannot fire
// (state->proven), as exported code runs them: without that check. Arithmetic wraps rather than
// overflowing in C, so a wrong proof gives a wrong number, not undefined behaviour; a check the proof
// does not cover (a field's width, a string's length) stays. In the --proofs build the check is made
// all the same and stops the program with a trap when it fires, as pnx_proven_fired does for the
// interpreter. The interpreter never calls these (D0054).
#if defined(PINAX_CHECK_PROOFS)
#define PNX_PROVEN_HOLDS(fires) \
    do {                        \
        if (fires)              \
            __builtin_trap();   \
    } while (0)
#else
#define PNX_PROVEN_HOLDS(fires) ((void)0)
#endif
PNX_INLINE int64_t pnx_wrap_add(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
PNX_INLINE int64_t pnx_wrap_sub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }
PNX_INLINE int64_t pnx_wrap_mul(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)b); }
PNX_OP(ADD_unchecked) {
    [[maybe_unused]] int64_t r;
    PNX_PROVEN_HOLDS(ckd_add(&r, R[OP_B(w)], R[OP_C(w)]));
    R[OP_A(w)] = pnx_wrap_add(R[OP_B(w)], R[OP_C(w)]);
    return PNX_R_OK;
}
PNX_OP(SUB_unchecked) {
    [[maybe_unused]] int64_t r;
    PNX_PROVEN_HOLDS(ckd_sub(&r, R[OP_B(w)], R[OP_C(w)]));
    R[OP_A(w)] = pnx_wrap_sub(R[OP_B(w)], R[OP_C(w)]);
    return PNX_R_OK;
}
PNX_OP(MUL_unchecked) {
    [[maybe_unused]] int64_t r;
    PNX_PROVEN_HOLDS(ckd_mul(&r, R[OP_B(w)], R[OP_C(w)]));
    R[OP_A(w)] = pnx_wrap_mul(R[OP_B(w)], R[OP_C(w)]);
    return PNX_R_OK;
}
PNX_OP(NEG_unchecked) {
    PNX_PROVEN_HOLDS(R[OP_B(w)] == INT64_MIN);
    R[OP_A(w)] = pnx_wrap_sub(0, R[OP_B(w)]);
    return PNX_R_OK;
}
PNX_OP(ADDI_unchecked) {
    [[maybe_unused]] int64_t r;
    PNX_PROVEN_HOLDS(ckd_add(&r, R[OP_B(w)], (int64_t)OP_SC(w)));
    R[OP_A(w)] = pnx_wrap_add(R[OP_B(w)], (int64_t)OP_SC(w));
    return PNX_R_OK;
}
PNX_OP(MULI_unchecked) {
    [[maybe_unused]] int64_t r;
    PNX_PROVEN_HOLDS(ckd_mul(&r, R[OP_B(w)], (int64_t)OP_SC(w)));
    R[OP_A(w)] = pnx_wrap_mul(R[OP_B(w)], (int64_t)OP_SC(w));
    return PNX_R_OK;
}
PNX_OP(AGET_unchecked) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const uint64_t index = (uint64_t)R[OP_B(w)];
    PNX_PROVEN_HOLDS(index >= g->length);
    R[OP_A(w)] = pnx_cell_get(g, index);
    return PNX_R_OK;
}
PNX_OP(ASET_unchecked) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const uint64_t index = (uint64_t)R[OP_B(w)];
    PNX_PROVEN_HOLDS(index >= g->length);
    pnx_cell_put(g, index, R[OP_A(w)]);
    return PNX_R_OK;
}
PNX_OP(ROW_unchecked) {
    const uint64_t index = (uint64_t)R[OP_B(w)];
    PNX_PROVEN_HOLDS(index >= st->globals[PNX_GX(st, x)].length);
    R[OP_A(w)] = (int64_t)index + 1;
    return PNX_R_OK;
}
// The row of a proven field access: what pnx_row_of gives when it passes.
PNX_INLINE uint64_t pnx_row_proven(const pnx_global *g, int64_t value) {
    [[maybe_unused]] uint64_t checked;
    PNX_PROVEN_HOLDS(pnx_row_of(g, value, &checked) != PNX_R_OK);
    return g->kind == PNX_G_POOL ? (uint32_t)(uint64_t)value - 1u : (uint64_t)value - 1u;
}
PNX_OP(FGET_unchecked) {
    const pnx_global *g = &st->globals[PNX_GF(st, x)];
    const uint64_t row = pnx_row_proven(g, R[OP_B(w)]);
    R[OP_A(w)] = pnx_load_width(g->ptr + row * g->elem_bytes + ((x >> 12) & 0xfffu), x >> 24);
    return PNX_R_OK;
}
PNX_OP(FSET_unchecked) {
    const pnx_global *g = &st->globals[PNX_GF(st, x)];
    const int64_t value = R[OP_A(w)];
    const uint64_t row = pnx_row_proven(g, R[OP_B(w)]);
    if (!pnx_fits_width(value, x >> 24))
        return PINAX_ERR_OVERFLOW;
    __builtin_memcpy(g->ptr + row * g->elem_bytes + ((x >> 12) & 0xfffu), &value, pnx_width_bytes[x >> 24]);
    return PNX_R_OK;
}
PNX_OP(FGETS_unchecked) {
    const pnx_global *g = &st->globals[PNX_GF(st, x)];
    const uint64_t row = pnx_row_proven(g, R[OP_B(w)]);
    const uint8_t *field = g->ptr + row * g->elem_bytes + ((x >> 12) & 0xfffu);
    const uint32_t length = field[0] <= (x >> 24) ? field[0] : x >> 24;
    S[OP_A(w)] = (pnx_scell){PNX_SEG_GLOBAL, length, (uint64_t)(field + 1 - st->segment[PNX_SEG_GLOBAL])};
    return PNX_R_OK;
}
PNX_OP(FSETS_unchecked) {
    const pnx_global *g = &st->globals[PNX_GF(st, x)];
    const pnx_scell value = S[OP_A(w)];
    const uint64_t row = pnx_row_proven(g, R[OP_B(w)]);
    if (value.length > (x >> 24))
        return PINAX_ERR_RANGE;
    uint8_t *field = g->ptr + row * g->elem_bytes + ((x >> 12) & 0xfffu);
    field[0] = (uint8_t)value.length;
    __builtin_memmove(field + 1, pnx_view_bytes(st, value), value.length);
    return PNX_R_OK;
}


// ---- strings ----------------------------------------------------------------------------

PNX_OP(SLEN) { R[OP_A(w)] = S[OP_B(w)].length; return PNX_R_OK; }
PNX_OP(SBYTE) {
    const pnx_scell s = S[OP_B(w)];
    const uint64_t index = (uint64_t)R[OP_C(w)];
    if (index >= s.length)
        return PINAX_ERR_RANGE;
    R[OP_A(w)] = pnx_view_bytes(st, s)[index];
    return PNX_R_OK;
}
PNX_OP(SNEXT) { // PNX_R_FAILED: the sequence is used up
    pnx_scell *rest = &S[OP_A(w)];
    if (rest->segment == PNX_SEG_DONE)
        return PNX_R_FAILED;
    const uint32_t n = pnx_find_byte(pnx_view_bytes(st, *rest), rest->length, (uint8_t)OP_C(w));
    st->charge += n != UINT32_MAX ? n : rest->length;
    if (n != UINT32_MAX) {
        S[OP_B(w)] = (pnx_scell){rest->segment, n, rest->offset};
        rest->offset += n + 1u;
        rest->length -= n + 1u;
    } else {
        S[OP_B(w)] = *rest;
        *rest = PNX_SNEXT_DONE;
    }
    return PNX_R_OK;
}
PNX_OP(SCUT) {
    pnx_scell *head = &S[OP_A(w)];
    const uint32_t n = pnx_find_byte(pnx_view_bytes(st, *head), head->length, (uint8_t)OP_C(w));
    if (n != UINT32_MAX) {
        S[OP_B(w)] = (pnx_scell){head->segment, head->length - n - 1u, head->offset + n + 1u};
        head->length = n;
    } else {
        S[OP_B(w)] = (pnx_scell){PNX_SEG_EMPTY, 0, 0};
    }
    return PNX_R_OK;
}
PNX_OP(TOINT) {
    const pnx_scell s = S[OP_B(w)];
    if (pnx_parse_int(pnx_view_bytes(st, s), s.length, &R[OP_A(w)]))
        return PNX_R_OK;
    st->fail = PINAX_ERR_FORMAT;
    return PNX_R_FAILED;
}

// ---- buffers ----------------------------------------------------------------------------

PNX_OP(BCLEAR) {
    const uint64_t zero = 0;
    __builtin_memcpy(st->globals[PNX_GX(st, OP_BX(w))].ptr, &zero, 8);
    return PNX_R_OK;
}
// The bytes of `value` in width code `code` (PNX_W_BE, PNX_W_VARINT): their count.
PNX_INLINE uint32_t pnx_store_code(uint8_t out[10], int64_t value, uint32_t code) {
    if (code == PNX_W_VARINT) {
        uint64_t v = (uint64_t)value;
        uint32_t n = 0;
        do {
            out[n++] = (uint8_t)((v & 0x7fu) | (v > 0x7fu ? 0x80u : 0u));
            v >>= 7;
        } while (v);
        return n;
    }
    const uint32_t n = pnx_width_bytes[code & 7u];
    for (uint32_t k = 0; k < n; ++k) // little-endian whatever the machine
        out[code & PNX_W_BE ? n - 1 - k : k] = (uint8_t)((uint64_t)value >> (8 * k));
    return n;
}
// The value at the front of `p` (`length` bytes) in width code `code`, and the bytes it took;
// 0 when there are not enough, or a varint is longer than ten bytes or past 64 bits.
PNX_INLINE uint32_t pnx_load_code(const uint8_t *p, uint32_t length, uint32_t code, int64_t *value) {
    if (code == PNX_W_VARINT) {
        uint64_t v = 0;
        for (uint32_t k = 0; k < length && k < 10; ++k) {
            if (k == 9 && p[k] > 1)
                return 0;
            v |= (uint64_t)(p[k] & 0x7fu) << (7 * k);
            if (!(p[k] & 0x80u)) {
                *value = (int64_t)v;
                return k + 1;
            }
        }
        return 0;
    }
    const uint32_t width = code & 7u, n = pnx_width_bytes[width];
    if (length < n)
        return 0;
    uint8_t le[8];
    for (uint32_t k = 0; k < n; ++k)
        le[k] = p[code & PNX_W_BE ? n - 1 - k : k];
    *value = pnx_load_width(le, width);
    return n;
}

PNX_OP(BPUT) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const int64_t value = R[OP_A(w)];
    const uint32_t code = OP_B(w);
    uint64_t len = pnx_buffer_len(g);
    if (code != PNX_W_VARINT && !pnx_fits_width(value, code & 7u))
        return PINAX_ERR_OVERFLOW;
    uint8_t bytes[10];
    const uint32_t n = pnx_store_code(bytes, value, code);
    if (len + n > g->capacity) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    __builtin_memcpy(g->ptr + 8 + len, bytes, n);
    len += n;
    __builtin_memcpy(g->ptr, &len, 8);
    return PNX_R_OK;
}
// B 0: one length byte, then the bytes (longer than 255 is a fault); B 1: the length as a varint
PNX_OP(BPUTS) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const pnx_scell s = S[OP_A(w)];
    uint64_t len = pnx_buffer_len(g);
    if (!OP_B(w) && s.length > 255)
        return PINAX_ERR_RANGE;
    uint8_t head[10];
    const uint32_t h = OP_B(w) ? pnx_store_code(head, s.length, PNX_W_VARINT) : (head[0] = (uint8_t)s.length, 1u);
    if (len + h + s.length > g->capacity) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    __builtin_memcpy(g->ptr + 8 + len, head, h);
    __builtin_memmove(g->ptr + 8 + len + h, pnx_view_bytes(st, s), s.length);
    len += h + s.length;
    __builtin_memcpy(g->ptr, &len, 8);
    return PNX_R_OK;
}
// The buffer cut back to R[A] bytes, or the list to R[A] elements; more than it holds, or
// fewer than none, is a fault.
PNX_OP(BTRUNC) {
    pnx_global    *g = &st->globals[PNX_GX(st, OP_BX(w))];
    const uint64_t n = (uint64_t)R[OP_A(w)];
    if (g->kind != PNX_G_BUFFER) {
        if (n > g->length)
            return PINAX_ERR_RANGE;
        g->length = (uint32_t)n;
        return PNX_R_OK;
    }
    if (n > pnx_buffer_len(g))
        return PINAX_ERR_RANGE;
    __builtin_memcpy(g->ptr, &n, 8);
    return PNX_R_OK;
}
// The bytes R[B] takes as a varint.
PNX_OP(VLEN) {
    uint8_t bytes[10];
    R[OP_A(w)] = pnx_store_code(bytes, R[OP_B(w)], PNX_W_VARINT);
    return PNX_R_OK;
}
PNX_OP(BVIEW) {
    const pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    S[OP_A(w)] = (pnx_scell){PNX_SEG_GLOBAL, (uint32_t)pnx_buffer_len(g),
                             (uint64_t)(g->ptr + 8 - st->segment[PNX_SEG_GLOBAL])};
    return PNX_R_OK;
}
PNX_OP(SGET) {
    pnx_scell *s = &S[OP_B(w)];
    const uint32_t n = pnx_load_code(pnx_view_bytes(st, *s), s->length, OP_C(w), &R[OP_A(w)]);
    if (!n) {
        st->fail = PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    s->offset += n;
    s->length -= n;
    return PNX_R_OK;
}
// C 0: a length byte, then the bytes; C 1: the length as a varint
PNX_OP(SGETS) {
    pnx_scell *s = &S[OP_B(w)];
    const uint8_t *p = pnx_view_bytes(st, *s);
    int64_t  n = 0;
    uint32_t h = 0;
    if (OP_C(w))
        h = pnx_load_code(p, s->length, PNX_W_VARINT, &n);
    else if (s->length)
        n = p[0], h = 1;
    if (!h || n < 0 || (uint64_t)n > s->length - h) {
        st->fail = PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    S[OP_A(w)] = (pnx_scell){s->segment, (uint32_t)n, s->offset + h};
    s->offset += h + (uint32_t)n;
    s->length -= h + (uint32_t)n;
    return PNX_R_OK;
}
// ---- failures and strings built in the region ---------------------------------------------

// A field of 1: with the number of the failure above it, for the FAILR after the defers (RFC-0061).
PNX_OP(GETFAIL) {
    R[OP_A(w)] = OP_BX(w) ? (int64_t)((uint64_t)(st->fail_serial & 0x7fffffffu) << 32 | (uint32_t)st->fail) : st->fail;
    return PNX_R_OK;
}

PNX_OP(RMARK) {
    S[OP_A(w)] = (pnx_scell){PNX_SEG_REGION, 0, st->region_used};
    return PNX_R_OK;
}

// Appends `n` bytes to the string in `cell`, which must end at the top of the region.
PNX_INLINE int pnx_region_append(pinax_state *st, pnx_scell *cell, const uint8_t *bytes, uint32_t n) {
    if (cell->segment != PNX_SEG_REGION || cell->offset + cell->length != st->region_used)
        return PINAX_ERR_STATE;
    if (n > st->region_len - st->region_used || n > UINT32_MAX - cell->length)
        return PINAX_ERR_FULL;
    __builtin_memmove(st->region + st->region_used, bytes, n);
    st->region_used += n;
    cell->length += n;
    return PNX_R_OK;
}
PNX_OP(RCATS) {
    const pnx_scell s = S[OP_B(w)];
    st->charge += s.length;
    return pnx_region_append(st, &S[OP_A(w)], pnx_view_bytes(st, s), s.length);
}
PNX_OP(RCATI) {
    uint8_t digits[24];
    const uint32_t n = pnx_format_int(R[OP_B(w)], digits);
    return pnx_region_append(st, &S[OP_A(w)], digits, n);
}
PNX_OP(RCATD) {
    if (OP_C(w) >= PNX_DEC_FIXED) { // fmt.fixed: C - PNX_DEC_FIXED decimals
        uint8_t text[PNX_FIXED_MAX];
        return pnx_region_append(st, &S[OP_A(w)], text, pnx_format_fixed(R[OP_B(w)], OP_C(w) - PNX_DEC_FIXED, text));
    }
    uint8_t digits[40];
    const uint32_t n = OP_C(w) == PNX_DEC_FLOAT ? pnx_format_float(R[OP_B(w)], digits) : pnx_format_dec(R[OP_B(w)], OP_C(w), digits);
    return pnx_region_append(st, &S[OP_A(w)], digits, n);
}
PNX_OP(STODEC) {
    const pnx_scell s = S[OP_B(w)];
    if (OP_C(w) == PNX_DEC_FLOAT ? pnx_parse_float(pnx_view_bytes(st, s), s.length, &R[OP_A(w)])
                                 : pnx_parse_dec(pnx_view_bytes(st, s), s.length, OP_C(w), &R[OP_A(w)]))
        return PNX_R_OK;
    st->fail = PINAX_ERR_FORMAT;
    return PNX_R_FAILED;
}
PNX_OP(DRESC) { // rounded half away from zero
    const int64_t v = R[OP_B(w)], p = pnx_pow10[OP_C(w)];
    int64_t q = v / p;
    const int64_t r = v % p;
    if ((r < 0 ? -r : r) >= p - (r < 0 ? -r : r)) // |r| * 2 >= p, without overflow
        q += v < 0 ? -1 : 1;
    R[OP_A(w)] = q;
    return PNX_R_OK;
}
PNX_OP(RCATB) {
    return R[OP_B(w)] ? pnx_region_append(st, &S[OP_A(w)], (const uint8_t *)"true", 4)
                      : pnx_region_append(st, &S[OP_A(w)], (const uint8_t *)"false", 5);
}

// ---- args (RFC-0049): values of mixed kinds in the region ------------------------------------
// A block of bytes in the region: a header of two u32 (the count and how many are put so far), then a slot of
// 16 bytes for each value (kind u8, scale u8, 2 bytes, length u32, payload i64), then the bytes of the strs.
// The payload of a str is its place from the start of the block. Everything a reader takes from a block it checks:
// the region may have been rewound under a stale view.
enum { PNX_ARG_INT = 1, PNX_ARG_BOOL, PNX_ARG_STR, PNX_ARG_DEC, PNX_ARG_FLOAT, PNX_ARG_MAX = 64 }; // FLOAT: args.k_float 5

PNX_OP(ARGHEAD) { // the string in S[A] is at the top of the region and empty
    pnx_scell *cell = &S[OP_A(w)];
    const uint32_t n = OP_B(w);
    if (n == 0 || n > PNX_ARG_MAX)
        return PINAX_ERR_STATE;
    uint8_t head[8 + 16 * PNX_ARG_MAX] = {0};
    __builtin_memcpy(head, &n, 4);
    return pnx_region_append(st, cell, head, 8 + 16 * n);
}
// Puts the next value of the block in S[A]: kind and scale in the slot, the payload
PNX_INLINE int pnx_arg_put(pinax_state *st, const pnx_scell *cell, uint32_t kind, uint32_t scale, uint32_t length, int64_t payload) {
    if (cell->segment != PNX_SEG_REGION || cell->length < 8)
        return PINAX_ERR_STATE;
    uint8_t *block = st->region + cell->offset;
    uint32_t count, filled;
    __builtin_memcpy(&count, block, 4);
    __builtin_memcpy(&filled, block + 4, 4);
    if (filled >= count || cell->length < 8 + 16ull * count)
        return PINAX_ERR_STATE;
    uint8_t *slot = block + 8 + 16 * filled;
    slot[0] = (uint8_t)kind;
    slot[1] = (uint8_t)scale;
    __builtin_memcpy(slot + 4, &length, 4);
    __builtin_memcpy(slot + 8, &payload, 8);
    ++filled;
    __builtin_memcpy(block + 4, &filled, 4);
    return PNX_R_OK;
}
PNX_OP(ARGPUTI) { return pnx_arg_put(st, &S[OP_A(w)], OP_C(w), 0, 0, R[OP_B(w)]); }
PNX_OP(ARGPUTD) { return pnx_arg_put(st, &S[OP_A(w)], PNX_ARG_DEC, OP_C(w), 0, R[OP_B(w)]); }
PNX_OP(ARGPUTS) {
    pnx_scell *cell = &S[OP_A(w)];
    const pnx_scell s = S[OP_B(w)];
    const uint32_t at = cell->length;
    st->charge += s.length;
    int rc = pnx_region_append(st, cell, pnx_view_bytes(st, s), s.length);
    if (rc != PNX_R_OK)
        return rc;
    return pnx_arg_put(st, cell, PNX_ARG_STR, 0, s.length, at);
}
// The slot `index` of the block in `a`: PNX_R_OK, or PNX_R_FAILED with st->fail (format: not a block of args; not found:
// an index out of range)
PNX_INLINE int pnx_arg_slot(pinax_state *st, pnx_scell a, int64_t index, const uint8_t **slot) {
    const uint8_t *block = pnx_view_bytes(st, a);
    uint32_t count = 0, filled = 0;
    if (a.length >= 8) {
        __builtin_memcpy(&count, block, 4);
        __builtin_memcpy(&filled, block + 4, 4);
    }
    if (a.length < 8 || count == 0 || count > PNX_ARG_MAX || filled != count || a.length < 8 + 16ull * count) {
        st->fail = PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    if (index < 0 || index >= (int64_t)count) {
        st->fail = PINAX_ERR_NOT_FOUND;
        return PNX_R_FAILED;
    }
    *slot = block + 8 + 16 * (uint32_t)index;
    return PNX_R_OK;
}
// RCATA: the values of the block in S[B], written as `cat` writes them, appended to the string in S[A]
PNX_OP(RCATA) {
    pnx_scell *cell = &S[OP_A(w)];
    const pnx_scell a = S[OP_B(w)];
    const uint8_t *block = pnx_view_bytes(st, a);
    uint32_t count = 0;
    if (a.length >= 8)
        __builtin_memcpy(&count, block, 4);
    for (uint32_t k = 0; k < count && k < PNX_ARG_MAX; ++k) {
        const uint8_t *slot;
        int rc = pnx_arg_slot(st, a, k, &slot);
        if (rc != PNX_R_OK)
            return PINAX_ERR_FORMAT; // a stale view: not a block any more
        int64_t payload;
        uint32_t length;
        __builtin_memcpy(&length, slot + 4, 4);
        __builtin_memcpy(&payload, slot + 8, 8);
        uint8_t text[40];
        switch (slot[0]) {
        case PNX_ARG_FLOAT: // as str.to_str writes one
            rc = pnx_region_append(st, cell, text, pnx_format_float(payload, text));
            break;
        case PNX_ARG_INT:
            rc = pnx_region_append(st, cell, text, pnx_format_int(payload, text));
            break;
        case PNX_ARG_BOOL:
            rc = payload ? pnx_region_append(st, cell, (const uint8_t *)"true", 4)
                         : pnx_region_append(st, cell, (const uint8_t *)"false", 5);
            break;
        case PNX_ARG_DEC:
            if (slot[1] > 18)
                return PINAX_ERR_FORMAT;
            rc = pnx_region_append(st, cell, text, pnx_format_dec(payload, slot[1], text));
            break;
        case PNX_ARG_STR:
            if (payload < 0 || (uint64_t)payload + length > a.length)
                return PINAX_ERR_FORMAT;
            st->charge += length;
            rc = pnx_region_append(st, cell, block + payload, length);
            break;
        default:
            return PINAX_ERR_FORMAT;
        }
        if (rc != PNX_R_OK)
            return rc;
    }
    return PNX_R_OK;
}

// ---- arrays and lists of integers ---------------------------------------------------------

PNX_OP(BARRIER) { // the host writes what it holds and waits for what it started (pinax_on_barrier)
    if (st->barrier)
        PNX_CALL_OUT(st, PNX_CB_BARRIER, st->barrier(st->barrier_user));
    return PNX_R_OK;
}
PNX_OP(GCAP) { R[OP_A(w)] = st->globals[PNX_GX(st, OP_BX(w))].capacity; return PNX_R_OK; }
PNX_OP(GLEN) { R[OP_A(w)] = st->globals[PNX_GX(st, OP_BX(w))].length; return PNX_R_OK; }
PNX_OP(GCLEAR) { // an array is zeroed; a list becomes empty
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    if (g->kind == PNX_G_LIST || g->kind == PNX_G_ROWS || g->kind == PNX_G_QUEUE) {
        g->length = g->head = 0;
        st->qturn += g->kind == PNX_G_QUEUE;
    }
    else
        __builtin_memset(g->ptr, 0, (size_t)g->capacity * g->elem_bytes);
    return PNX_R_OK;
}
PNX_OP(ADDROW) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    if (g->length == g->capacity) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    __builtin_memset(g->ptr + (size_t)g->length * g->elem_bytes, 0, g->elem_bytes);
    R[OP_A(w)] = (int64_t)++g->length;
    return PNX_R_OK;
}
PNX_OP(LPUSH) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    if (g->length == g->capacity) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    pnx_cell_put(g, g->length, R[OP_A(w)]);
    ++g->length;
    return PNX_R_OK;
}
PNX_OP(LPOP) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    if (g->length == 0) {
        st->fail = PINAX_ERR_RANGE;
        return PNX_R_FAILED;
    }
    --g->length;
    R[OP_A(w)] = pnx_cell_get(g, g->length);
    return PNX_R_OK;
}
// Appends a copy of row R[A] of table x (a list or an array of the same record) to the
// list of records BX. Fails with full.
PNX_OP(LCOPYR) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    const pnx_global *from = &st->globals[PNX_GX(st, x)];
    uint64_t row;
    const int bad = pnx_row_of(from, R[OP_A(w)], &row);
    if (bad)
        return bad;
    if (g->length == g->capacity) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    __builtin_memmove(g->ptr + (size_t)g->length * g->elem_bytes, from->ptr + row * from->elem_bytes, g->elem_bytes);
    ++g->length;
    return PNX_R_OK;
}

// A list of str(N) is a table of text cells: push copies the text into a new last cell (too
// long is a fault, as a store is), pop copies the last cell's text into the region and drops it.
PNX_OP(LPUSHS) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    const pnx_scell value = S[OP_A(w)];
    if (g->length == g->capacity) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    if (value.length > g->elem_bytes - 1)
        return PINAX_ERR_RANGE;
    uint8_t *cell = g->ptr + (size_t)g->length * g->elem_bytes;
    cell[0] = (uint8_t)value.length;
    __builtin_memmove(cell + 1, pnx_view_bytes(st, value), value.length);
    ++g->length;
    return PNX_R_OK;
}
PNX_OP(LPOPS) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    if (g->length == 0) {
        st->fail = PINAX_ERR_RANGE;
        return PNX_R_FAILED;
    }
    const uint8_t *cell = g->ptr + (size_t)(g->length - 1) * g->elem_bytes;
    // never more than N: the cell may have come from a file or bound memory (as FGETS)
    const uint32_t n = cell[0] < g->elem_bytes ? cell[0] : g->elem_bytes - 1;
    uint8_t *copy = n ? pnx_region_alloc(st, n) : NULL;
    if (n && !copy)
        return PINAX_ERR_FULL;
    --g->length;
    if (!n) {
        S[OP_A(w)] = (pnx_scell){PNX_SEG_EMPTY, 0, 0};
        return PNX_R_OK;
    }
    __builtin_memcpy(copy, cell + 1, n);
    S[OP_A(w)] = (pnx_scell){PNX_SEG_REGION, n, (uint64_t)(copy - st->region)};
    return PNX_R_OK;
}
PNX_OP(SFIND) {
    const pnx_scell hay = S[OP_B(w)], part = S[OP_C(w)];
    const uint32_t at = pnx_find(pnx_view_bytes(st, hay), hay.length, pnx_view_bytes(st, part), part.length);
    st->charge += at != UINT32_MAX ? at : hay.length;
    if (at == UINT32_MAX) {
        st->fail = PINAX_ERR_NOT_FOUND;
        return PNX_R_FAILED;
    }
    R[OP_A(w)] = at;
    return PNX_R_OK;
}

PNX_INLINE bool pnx_is_space(uint8_t c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}
PNX_OP(SWORD) { // PNX_R_FAILED: no word is left
    pnx_scell *rest = &S[OP_A(w)];
    const uint8_t *bytes = pnx_view_bytes(st, *rest);
    uint32_t i = 0;
    while (i < rest->length && pnx_is_space(bytes[i]))
        ++i;
    uint32_t end = i;
    while (end < rest->length && !pnx_is_space(bytes[end]))
        ++end;
    if (end == i) {
        rest->offset += rest->length;
        rest->length = 0;
        return PNX_R_FAILED;
    }
    S[OP_B(w)] = (pnx_scell){rest->segment, end - i, rest->offset + i};
    rest->offset += end;
    rest->length -= end;
    st->charge += end;
    return PNX_R_OK;
}
PNX_OP(ERRTEXT) {
    const int64_t e = R[OP_B(w)];
    if (e >= PNX_ERR_DECLARED && e - PNX_ERR_DECLARED < st->head->n_errs) { // a declared code (RFC-0037)
        const pnx_sconst name = st->errs[e - PNX_ERR_DECLARED];
        S[OP_A(w)] = (pnx_scell){PNX_SEG_CONST, name.length, name.offset};
        return PNX_R_OK;
    }
    uint32_t offset, length;
    pnx_err_name(e, &offset, &length);
    S[OP_A(w)] = (pnx_scell){PNX_SEG_STATIC, length, offset};
    return PNX_R_OK;
}

// ---- buffers, views, indexes --------------------------------------------------------------

PNX_INLINE int pnx_buffer_append(pinax_state *st, const pnx_global *g, const uint8_t *bytes, uint32_t n) {
    uint64_t len = pnx_buffer_len(g);
    if (n > g->capacity - len) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    __builtin_memmove(g->ptr + 8 + len, bytes, n);
    len += n;
    __builtin_memcpy(g->ptr, &len, 8);
    return PNX_R_OK;
}
PNX_OP(BCAT) {
    const pnx_scell s = S[OP_A(w)];
    st->charge += s.length;
    return pnx_buffer_append(st, &st->globals[PNX_GX(st, OP_BX(w))], pnx_view_bytes(st, s), s.length);
}
PNX_OP(BCATI) {
    uint8_t digits[24];
    const uint32_t n = pnx_format_int(R[OP_A(w)], digits);
    return pnx_buffer_append(st, &st->globals[PNX_GX(st, OP_BX(w))], digits, n);
}

#define PNX_VIEW_OP(name, expr_offset, expr_length)                                                \
    PNX_OP(name) {                                                                                 \
        const pnx_scell s = S[OP_B(w)];                                                            \
        if (R[OP_C(w)] < 0)                                                                        \
            return PINAX_ERR_RANGE;                                                                \
        const uint32_t n = (uint64_t)R[OP_C(w)] > s.length ? s.length : (uint32_t)R[OP_C(w)];      \
        S[OP_A(w)] = (pnx_scell){s.segment, (expr_length), s.offset + (expr_offset)};              \
        return PNX_R_OK;                                                                           \
    }
PNX_VIEW_OP(STAKE, 0u, n)
PNX_VIEW_OP(SSKIP, n, s.length - n)
PNX_VIEW_OP(STAKEL, s.length - n, n)
PNX_VIEW_OP(SSKIPL, 0u, s.length - n)

PNX_OP(SPRE) {
    const pnx_scell s = S[OP_B(w)], p = S[OP_C(w)];
    R[OP_A(w)] = p.length <= s.length &&
                 (p.length == 0 || __builtin_memcmp(pnx_view_bytes(st, s), pnx_view_bytes(st, p), p.length) == 0);
    return PNX_R_OK;
}
PNX_OP(SSUF) {
    const pnx_scell s = S[OP_B(w)], p = S[OP_C(w)];
    R[OP_A(w)] = p.length <= s.length &&
                 (p.length == 0 || __builtin_memcmp(pnx_view_bytes(st, s) + (s.length - p.length),
                                                    pnx_view_bytes(st, p), p.length) == 0);
    return PNX_R_OK;
}
PNX_OP(SHAS) {
    const pnx_scell s = S[OP_B(w)], p = S[OP_C(w)];
    R[OP_A(w)] = pnx_find(pnx_view_bytes(st, s), s.length, pnx_view_bytes(st, p), p.length) != UINT32_MAX;
    st->charge += s.length;
    return PNX_R_OK;
}

PNX_OP(SREPL) {
    const pnx_scell s = S[OP_B(w)], old = S[OP_C(w)], with = S[x];
    const uint8_t *bytes = pnx_view_bytes(st, s), *from = pnx_view_bytes(st, old), *to = pnx_view_bytes(st, with);
    pnx_scell out = {PNX_SEG_REGION, 0, st->region_used};
    uint32_t at = 0;
    while (old.length != 0 && at < s.length) {
        const uint32_t hit = pnx_find(bytes + at, s.length - at, from, old.length);
        if (hit == UINT32_MAX)
            break;
        int r = pnx_region_append(st, &out, bytes + at, hit);
        if (r == PNX_R_OK)
            r = pnx_region_append(st, &out, to, with.length);
        if (r != PNX_R_OK)
            return r;
        at += hit + old.length;
    }
    const int r = pnx_region_append(st, &out, bytes + at, s.length - at);
    if (r != PNX_R_OK)
        return r;
    st->charge += (uint64_t)s.length + out.length;
    S[OP_A(w)] = out;
    return PNX_R_OK;
}

PNX_OP(QPUT) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    if (g->length == g->capacity) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    const uint32_t at = (uint32_t)(((uint64_t)g->head + g->length) % g->capacity);
    pnx_cell_put(g, at, R[OP_A(w)]);
    ++g->length;
    ++st->qturn;
    return PNX_R_OK;
}
PNX_OP(QTAKE) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    if (g->length == 0) {
        st->fail = PINAX_ERR_RANGE;
        return PNX_R_FAILED;
    }
    R[OP_A(w)] = pnx_cell_get(g, g->head);
    g->head = g->head + 1 == g->capacity ? 0 : g->head + 1;
    --g->length;
    ++st->qturn;
    return PNX_R_OK;
}
PNX_OP(QPEEK) {
    const pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    if (g->length == 0) {
        st->fail = PINAX_ERR_RANGE;
        return PNX_R_FAILED;
    }
    R[OP_A(w)] = pnx_cell_get(g, g->head);
    return PNX_R_OK;
}

PNX_OP(PALLOC) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    if (g->head == 0) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    const uint32_t slot = g->head - 1;
    uint8_t *meta = g->ptr + (size_t)g->capacity * g->elem_bytes + (size_t)slot * 8;
    uint32_t generation;
    __builtin_memcpy(&generation, meta, 4);
    __builtin_memcpy(&g->head, meta + 4, 4);
    ++generation; // odd: handed out
    __builtin_memcpy(meta, &generation, 4);
    __builtin_memset(g->ptr + (size_t)slot * g->elem_bytes, 0, g->elem_bytes);
    R[OP_A(w)] = (int64_t)((uint64_t)generation << 32 | (slot + 1u));
    return PNX_R_OK;
}
// Gives slot `row` (its number) of pool `gi` back; first takes it out of every index over the pool
// (RFC-0038). A pool's `key` is nonzero once an index over it was loaded.
PNX_INLINE void pnx_pool_give(pinax_state *st, uint32_t gi, uint64_t row);
PNX_OP(PFREE) {
    const uint32_t gi = PNX_GX(st, OP_BX(w));
    uint64_t row;
    const int bad = pnx_row_of(&st->globals[gi], R[OP_A(w)], &row);
    if (bad)
        return bad;
    pnx_pool_give(st, gi, row);
    return PNX_R_OK;
}
PNX_OP(PALIVE) {
    uint64_t row;
    R[OP_A(w)] = pnx_row_of(&st->globals[PNX_GX(st, x)], R[OP_B(w)], &row) == PNX_R_OK;
    return PNX_R_OK;
}


// ---- the module sheet (RFC-0042) -----------------------------------------------------------
// One instruction for every word: C says which, A the first int register, B the str register, the
// second word the buffer. A failure ends with PNX_R_FAILED and the number in st->fail; a mistake of the
// program (a row or column outside the sheet, a buffer that is no sheet) is a fault.
PNX_INLINE int pnx_sheet_status(pinax_state *st, pnx_sheet_result e) {
    switch (e) {
    case PNX_SH_OK: return PNX_R_OK;
    case PNX_SH_FULL: st->fail = PINAX_ERR_FULL; return PNX_R_FAILED;
    case PNX_SH_KIND: st->fail = PINAX_ERR_FORMAT; return PNX_R_FAILED;
    case PNX_SH_NONE: st->fail = PINAX_ERR_NOT_FOUND; return PNX_R_FAILED;
    case PNX_SH_VALUE: st->fail = PINAX_ERR_RANGE; return PNX_R_FAILED;
    case PNX_SH_OVERFLOW: return PINAX_ERR_OVERFLOW;
    case PNX_SH_STATE: return PINAX_ERR_STATE; // no current sheet
    default: return PINAX_ERR_RANGE;
    }
}

PNX_INLINE int pnx_sheet_exec(pinax_state *st, int64_t *R, pnx_scell *S, uint32_t w, uint32_t x) {
#if defined(PINAX_NO_SHEET) // the module sheet is left out of this build (D0122): the loader refuses its instructions
    (void)st, (void)R, (void)S, (void)w, (void)x;
    return PINAX_ERR_FORMAT;
#else
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    uint8_t         *b = g->ptr + 8;
    const uint32_t   cap = g->capacity;
    int64_t *const   r = R + OP_A(w);
    pnx_scell       *s = S + OP_B(w);
    const uint8_t   *sb = NULL;
    uint32_t         sn = 0;
    int64_t          out = 0;
    uint64_t         scanned = 0;
    pnx_sheet_result e = PNX_SH_OK;
    const pnx_shword *word = &pnx_shwords[OP_C(w)];
    if (pnx_shhas(word->in, 's')) {
        sb = pnx_view_bytes(st, *s);
        sn = s->length;
        st->charge += sn;
    }
    switch (OP_C(w)) {
    case PNX_SHW_OPEN_BOOK:
        e = pnx_sheet_open(b, cap, (uint32_t)r[0] == r[0] && r[0] > 0 ? (uint32_t)r[0] : 0);
        if (e == PNX_SH_OK) {
            const uint64_t all = cap;
            __builtin_memcpy(g->ptr, &all, 8); // the buffer reads as full: nothing appends over a book
        }
        st->charge += cap / 64;
        break;
    case PNX_SHW_CREATE: case PNX_SHW_CREATE_COLS:
        e = pnx_sheet_create(b, cap, sb, sn, r[0], r[1], OP_C(w) == PNX_SHW_CREATE_COLS, &out);
        r[0] = out;
        break;
    case PNX_SHW_USE: e = pnx_sheet_use(b, cap, sb, sn); break;
    case PNX_SHW_USE_N: e = pnx_sheet_use_n(b, cap, r[0]); break;
    case PNX_SHW_CURRENT: e = pnx_sheet_current(b, cap, &out); r[0] = out; break;
    case PNX_SHW_SHEETS: e = pnx_sheet_sheets(b, cap, &out); r[0] = out; break;
    case PNX_SHW_SHEET_NAME: {
        uint32_t off = 0, len = 0;
        e = pnx_sheet_sheet_name(b, cap, r[0], &off, &len);
        if (e == PNX_SH_OK)
            *s = (pnx_scell){PNX_SEG_GLOBAL, len, (uint64_t)(b + off - st->segment[PNX_SEG_GLOBAL])};
        break;
    }
    case PNX_SHW_FIND_SHEET: e = pnx_sheet_find_sheet(b, cap, sb, sn, &out); r[0] = out; break;
    case PNX_SHW_DROP: e = pnx_sheet_drop(b, cap, sb, sn); st->charge += cap / 256; break;
    case PNX_SHW_RENAME: e = pnx_sheet_rename(b, cap, r[0], sb, sn); break;
    case PNX_SHW_COPY_TO: e = pnx_sheet_copy_to(b, cap, r[0], r[1], r[2], r[3], r[4]); break;
    case PNX_SHW_INDEX: e = pnx_sheet_index(b, cap, r[0]); st->charge += (uint64_t)pnx_sheet_rows(b, cap) * 4; break;
    case PNX_SHW_DROP_INDEX: e = pnx_sheet_drop_index(b, cap, r[0]); break;
    case PNX_SHW_INDEXED: e = pnx_sheet_indexed(b, cap, r[0], &out); r[0] = out; break;
    case PNX_SHW_ROWS: e = pnx_sheet_dim(b, cap, 0, &out); r[0] = out; break;
    case PNX_SHW_COLS: e = pnx_sheet_dim(b, cap, 1, &out); r[0] = out; break;
    case PNX_SHW_ROWS_MAX: e = pnx_sheet_dim(b, cap, 2, &out); r[0] = out; break;
    case PNX_SHW_ADD_ROW: {
        uint32_t row = 0;
        e = pnx_sheet_add_row(b, cap, &row);
        r[0] = row;
        break;
    }
    case PNX_SHW_TRUNCATE_ROWS: e = r[0] < 0 || r[0] > UINT32_MAX ? PNX_SH_RANGE : pnx_sheet_truncate_rows(b, cap, (uint32_t)r[0]); st->charge += pnx_sheet_rows(b, cap); break;
    case PNX_SHW_WIDEN: e = r[0] < 0 || r[0] > UINT32_MAX ? PNX_SH_RANGE : pnx_sheet_widen(b, cap, (uint32_t)r[0]); st->charge += (uint64_t)pnx_sheet_rows(b, cap) * pnx_sheet_cols(b, cap); break;
    case PNX_SHW_CLEAR: e = pnx_sheet_clear(b, cap); break;
    case PNX_SHW_COMPACT: e = pnx_sheet_compact(b, cap); st->charge += cap / 64; break;
    case PNX_SHW_PUT_INT: e = pnx_sheet_put_int(b, cap, r[0], r[1], r[2]); break;
    case PNX_SHW_PUT_BOOL: e = pnx_sheet_put_bool(b, cap, r[0], r[1], r[2]); break;
    case PNX_SHW_PUT_DATE: e = pnx_sheet_put_date(b, cap, r[0], r[1], r[2]); break;
    case PNX_SHW_PUT_DEC: e = pnx_sheet_put_dec(b, cap, r[0], (uint32_t)r[3], r[1], r[2]); break;
    case PNX_SHW_PUT_FLOAT: e = pnx_sheet_put_float(b, cap, r[0], r[1], r[2]); break;
    case PNX_SHW_GET_FLOAT: e = pnx_sheet_get_float(b, cap, r[0], r[1], &out); r[0] = out; break;
    case PNX_SHW_PUT_STR: e = pnx_sheet_put_str(b, cap, sb, sn, r[0], r[1]); break;
    case PNX_SHW_CLEAR_CELL: e = pnx_sheet_clear_cell(b, cap, r[0], r[1]); break;
    case PNX_SHW_COPY_CELL: e = pnx_sheet_copy_cell(b, cap, r[0], r[1], r[2], r[3]); break;
    case PNX_SHW_KIND: e = pnx_sheet_kind(b, cap, r[0], r[1], &out); r[0] = out; break;
    case PNX_SHW_IS_EMPTY: e = pnx_sheet_kind(b, cap, r[0], r[1], &out); r[0] = out == 0; break;
    case PNX_SHW_GET_INT: e = pnx_sheet_get_int(b, cap, r[0], r[1], &out); r[0] = out; break;
    case PNX_SHW_GET_BOOL: e = pnx_sheet_get_bool(b, cap, r[0], r[1], &out); r[0] = out; break;
    case PNX_SHW_GET_DATE: e = pnx_sheet_get_date(b, cap, r[0], r[1], &out); r[0] = out; break;
    case PNX_SHW_GET_DEC:
        e = r[2] < 0 || r[2] > 18 ? PNX_SH_RANGE : pnx_sheet_get_dec(b, cap, r[0], r[1], (uint32_t)r[2], &out);
        r[0] = out;
        break;
    case PNX_SHW_GET_STR: {
        uint32_t off = 0, len = 0;
        e = pnx_sheet_get_str(b, cap, r[0], r[1], &off, &len);
        if (e == PNX_SH_OK)
            *s = len ? (pnx_scell){PNX_SEG_GLOBAL, len, (uint64_t)(b + off - st->segment[PNX_SEG_GLOBAL])}
                     : (pnx_scell){PNX_SEG_EMPTY, 0, 0};
        break;
    }
    case PNX_SHW_FIND_ROW_INT: e = pnx_sheet_find_int(b, cap, false, r[0], r[1], 0, &out, &scanned); r[0] = out; goto scan;
    case PNX_SHW_FIND_COL_INT: e = pnx_sheet_find_int(b, cap, true, r[0], r[1], 0, &out, &scanned); r[0] = out; goto scan;
    case PNX_SHW_FIND_ROW_FROM_INT: e = pnx_sheet_find_int(b, cap, false, r[0], r[1], r[2], &out, &scanned); r[0] = out; goto scan;
    case PNX_SHW_FIND_COL_FROM_INT: e = pnx_sheet_find_int(b, cap, true, r[0], r[1], r[2], &out, &scanned); r[0] = out; goto scan;
    case PNX_SHW_FIND_ROW_STR: e = pnx_sheet_find_str(b, cap, false, sb, sn, r[0], 0, &out, &scanned); r[0] = out; goto scan;
    case PNX_SHW_FIND_COL_STR: e = pnx_sheet_find_str(b, cap, true, sb, sn, r[0], 0, &out, &scanned); r[0] = out; goto scan;
    case PNX_SHW_FIND_ROW_FROM_STR: e = pnx_sheet_find_str(b, cap, false, sb, sn, r[0], r[1], &out, &scanned); r[0] = out; goto scan;
    case PNX_SHW_FIND_COL_FROM_STR: e = pnx_sheet_find_str(b, cap, true, sb, sn, r[0], r[1], &out, &scanned); r[0] = out; goto scan;
    case PNX_SHW_WHERE_INT: e = pnx_sheet_where(b, cap, false, r[0], r[1], r[2], NULL, 0, &scanned); goto scan;
    case PNX_SHW_WHERE_STR: e = pnx_sheet_where(b, cap, true, r[0], r[1], 0, sb, sn, &scanned); goto scan;
    case PNX_SHW_NARROW_INT: e = pnx_sheet_narrow(b, cap, false, r[0], r[1], r[2], NULL, 0, &scanned); goto scan;
    case PNX_SHW_NARROW_STR: e = pnx_sheet_narrow(b, cap, true, r[0], r[1], 0, sb, sn, &scanned); goto scan;
    scan:
        st->charge += scanned;
        break;
    case PNX_SHW_SELECT_ALL: e = pnx_sheet_select_all(b, cap); break;
    case PNX_SHW_SEL_LEN: r[0] = pnx_sheet_sel_len(b, cap); break;
    case PNX_SHW_SEL_ROW: e = pnx_sheet_sel_row(b, cap, r[0], &out); r[0] = out; break;
    case PNX_SHW_SUM_COL: case PNX_SHW_MIN_COL: case PNX_SHW_MAX_COL: case PNX_SHW_COUNT_COL:
    case PNX_SHW_SUM_ROW: case PNX_SHW_MIN_ROW: case PNX_SHW_MAX_ROW: case PNX_SHW_COUNT_ROW:
    case PNX_SHW_SUM_SEL: case PNX_SHW_MIN_SEL: case PNX_SHW_MAX_SEL: case PNX_SHW_COUNT_SEL: {
        const uint32_t k = OP_C(w) - PNX_SHW_SUM_COL;
        e = pnx_sheet_total(b, cap, (int)(k % 4), (int)(k / 4), r[0], &out, &scanned);
        r[0] = out;
        st->charge += scanned;
        break;
    }
    case PNX_SHW_ORDER_BY: case PNX_SHW_ORDER_BY_DESC:
        e = pnx_sheet_order_by(b, cap, r[0], OP_C(w) == PNX_SHW_ORDER_BY_DESC, &scanned);
        st->charge += scanned;
        break;
    case PNX_SHW_LOAD_CSV: case PNX_SHW_LOAD_XLSX: case PNX_SHW_SAVE_CSV: case PNX_SHW_SAVE_XLSX: { // the file: the buffer a GSEL chose (RFC-0045)
        const pnx_global *og = &st->globals[st->gsel];
        if (st->gsel == PNX_GX(st, x))
            return PINAX_ERR_STATE; // the file and the book are one buffer
        uint8_t       *ob = og->ptr + 8;
        const uint64_t olen = pnx_buffer_len(og), ocap = og->capacity;
        uint64_t       work = 0;
        out = 0;
        if (OP_C(w) == PNX_SHW_LOAD_CSV)
            e = pnx_sheet_load_csv(b, cap, ob, olen, (int)r[0] == r[0] ? (int)r[0] : -1, &out, &work);
        else if (OP_C(w) == PNX_SHW_LOAD_XLSX) {
            // With a budget, no more inflating than the run was given can pay, 16 bytes to an instruction (RFC-0059 I7):
            // `left` as the run started or the task's turn took it, the budget before the turn (a turn limit shares
            // the work, it does not stop it). A turn limit alone sets no limit.
            uint64_t pay = st->left;
            if (st->task && st->task->turns && st->task->outer > pay)
                pay = st->task->outer;
            const uint64_t limit = !st->budget ? UINT64_MAX : pay > UINT64_MAX / 16 ? UINT64_MAX : pay * 16;
            e = pnx_sheet_load_xlsx(b, cap, ob, olen, ocap, (int)r[0] == r[0] ? (int)r[0] : -1, r[1], limit, &out, &work);
        } else {
            e = OP_C(w) == PNX_SHW_SAVE_CSV ? pnx_sheet_save_csv(b, cap, ob, ocap, &out, &work)
                                             : pnx_sheet_save_xlsx(b, cap, ob, ocap, &out, &work);
            const uint64_t len = e == PNX_SH_OK ? (uint64_t)out : 0;
            __builtin_memcpy(og->ptr, &len, 8);
        }
        st->charge += work;
        r[0] = out;
        break;
    }
    default: return PINAX_ERR_STATE;
    }
    return pnx_sheet_status(st, e);
#endif
}
PNX_OP(SHEET) { return pnx_sheet_exec(st, R, S, w, x); }
PNX_OP(SHEETF) { return pnx_sheet_exec(st, R, S, w, x); }
PNX_OP(SHEETR) { return pnx_sheet_exec(st, R, S, w, x); }
PNX_OP(SHEETRF) { return pnx_sheet_exec(st, R, S, w, x); }


// ---- the words of json, toml and md that read a text (RFC-0046) ----------------------------------------------
PNX_INLINE pnx_scell pnx_text_slice(pnx_scell base, uint32_t start, uint32_t len) {
    return (pnx_scell){base.segment, len, base.offset + start};
}
// Bytes decoded into the region: a string with escapes (toml: its escapes; json: its escapes). PNX_R_OK, PNX_R_FAILED
// (format), or the fault PINAX_ERR_FULL.
PNX_INLINE int pnx_text_decoded(pinax_state *st, pnx_scell *out, pnx_scell base, uint32_t start, uint32_t len, bool toml) {
    const uint8_t *bytes = pnx_view_bytes(st, base);
    const uint32_t before = st->region_used;
    uint8_t       *copy = len ? pnx_region_alloc(st, len) : NULL;
    if (len && !copy)
        return PINAX_ERR_FULL;
    const uint32_t n = toml ? pnx_toml_decode(bytes + start, len, copy) : pnx_json_unescape(bytes + start, len, copy);
    if (n >= PNX_TXT_BAD) {
        pnx_region_give_back(st, before);
        st->fail = PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    st->region_used = (uint32_t)(copy - st->region) + n;
    *out = (pnx_scell){PNX_SEG_REGION, n, (uint64_t)(copy - st->region)};
    return PNX_R_OK;
}
// A toml value: a string is given without its quotes and decoded when it has escapes; anything else as written.
PNX_INLINE int pnx_text_toml_value(pinax_state *st, pnx_scell *out, pnx_scell base, int kind, uint32_t off, uint32_t len) {
    if (kind != PNX_TOML_STRING) {
        *out = pnx_text_slice(base, off, len);
        return PNX_R_OK;
    }
    uint32_t a = 0, n = 0;
    const int how = len ? pnx_toml_string(pnx_view_bytes(st, base) + off, len, &a, &n) : -1;
    if (how < 0) {
        st->fail = PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    if (how == 0) {
        *out = pnx_text_slice(base, off + a, n);
        return PNX_R_OK;
    }
    return pnx_text_decoded(st, out, base, off + a, n, true);
}

// RFC-0051: the rails json.items and json.members. ENTER: the array (object) the path names in the text, `rest` just past its
// opening bracket. ELEMENT: the next element (member) of the container `rest` is in, and `rest` past it; at its closing bracket
// the walk is over: PNX_R_FAILED with the fail code 0 (a failure of the text has a code).
PNX_INLINE int pnx_json_enter(pinax_state *st, pnx_scell path, pnx_scell text, bool object, pnx_scell *out) {
    const uint8_t *tb = pnx_view_bytes(st, text);
    int            kind = 0;
    uint32_t       a = 0, b = 0;
    bool           escaped = false;
    st->charge += text.length + path.length;
    const int rc = pnx_json_at(tb, text.length, pnx_view_bytes(st, path), path.length, &kind, &a, &b, &escaped);
    if (rc <= 0) {
        st->fail = rc == 0 ? PINAX_ERR_NOT_FOUND : PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    if (kind != (object ? PNX_JSON_OBJECT : PNX_JSON_ARRAY)) {
        st->fail = PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    uint32_t start = 0, len = 0, past = 0;
    bool     esc = false;
    if (pnx_json_next(tb + a, b, &start, &len, &esc, &past) <= 0) {
        st->fail = PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    *out = pnx_text_slice(text, a + past, b - past);
    return PNX_R_OK;
}
PNX_INLINE int pnx_json_element(pinax_state *st, pnx_scell rest, bool member, int *kind_out, pnx_scell *key, pnx_scell *value,
                                pnx_scell *after) {
    const uint8_t *tb = pnx_view_bytes(st, rest);
    const uint32_t n = rest.length;
    uint32_t       start = 0, len = 0, past = 0, off = 0;
    bool           esc = false;
    int            kind = pnx_json_next(tb, n, &start, &len, &esc, &past);
    st->charge += past;
    if (kind <= 0) {
        st->fail = PINAX_ERR_FORMAT; // the container is not closed
        return PNX_R_FAILED;
    }
    if (kind == (member ? PNX_JSON_OBJECT_END : PNX_JSON_ARRAY_END)) {
        *after = pnx_text_slice(rest, past, n - past);
        st->fail = 0;
        return PNX_R_FAILED;
    }
    if (member) {
        if (kind != PNX_JSON_KEY) {
            st->fail = PINAX_ERR_FORMAT;
            return PNX_R_FAILED;
        }
        *key = pnx_text_slice(rest, start, len);
        if (esc) {
            const int rc = pnx_text_decoded(st, key, rest, start, len, false);
            if (rc != PNX_R_OK)
                return rc;
        }
        off = past;
        kind = pnx_json_next(tb + off, n - off, &start, &len, &esc, &past);
        st->charge += past;
        if (kind <= 0 || kind == PNX_JSON_KEY || kind == PNX_JSON_OBJECT_END || kind == PNX_JSON_ARRAY_END) {
            st->fail = PINAX_ERR_FORMAT;
            return PNX_R_FAILED;
        }
    }
    if (kind == PNX_JSON_OBJECT_END || kind == PNX_JSON_ARRAY_END || kind == PNX_JSON_KEY) {
        st->fail = PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    uint32_t reach = past;
    if (kind == PNX_JSON_OBJECT || kind == PNX_JSON_ARRAY) { // the whole value, as written
        uint32_t whole = 0;
        if (pnx_json_skip(tb + off, n - off, &whole) <= 0) {
            st->fail = PINAX_ERR_FORMAT;
            return PNX_R_FAILED;
        }
        st->charge += whole;
        len = off + whole - (off + start);
        reach = whole;
    }
    *value = pnx_text_slice(rest, off + start, len);
    if (esc && kind == PNX_JSON_STRING) {
        const int rc = pnx_text_decoded(st, value, rest, off + start, len, false);
        if (rc != PNX_R_OK)
            return rc;
    }
    *kind_out = kind;
    *after = pnx_text_slice(rest, off + reach, n - off - reach);
    return PNX_R_OK;
}

PNX_INLINE int pnx_text_exec(pinax_state *st, int64_t *R, pnx_scell *S, uint32_t w, uint32_t x, bool buffered) {
    if (OP_C(w) >= PNX_TXW_COUNT)
        return PINAX_ERR_STATE;
    const pnx_txword *word = &pnx_txwords[OP_C(w)];
    int64_t *const    r = R + OP_A(w);
    pnx_scell        *s = S + OP_B(w);
    const bool        two = word->in[0] == 's' && word->in[1] == 's';
    const pnx_scell   first = s[0], text = s[two ? 1 : 0];
    const uint8_t    *tb = pnx_view_bytes(st, text);
    const uint32_t    tn = text.length;
    st->charge += tn;
    int kind = 0;
    uint32_t a = 0, b = 0, c = 0, d = 0, past = 0;
    int rc;
    pnx_scell value = {0}, key = {0};
    switch (OP_C(w)) {
    case PNX_TXW_JSON_VALID: r[0] = pnx_json_valid(tb, tn); return PNX_R_OK;
    case PNX_TXW_TOML_VALID: r[0] = pnx_toml_valid(tb, tn); return PNX_R_OK;
    case PNX_TXW_JSON_AT: {
        bool escaped = false;
        st->charge += first.length;
        rc = pnx_json_at(tb, tn, pnx_view_bytes(st, first), first.length, &kind, &a, &b, &escaped);
        if (rc <= 0) {
            st->fail = rc == 0 ? PINAX_ERR_NOT_FOUND : PINAX_ERR_FORMAT;
            return PNX_R_FAILED;
        }
        value = pnx_text_slice(text, a, b);
        if (escaped && (rc = pnx_text_decoded(st, &value, text, a, b, false)) != PNX_R_OK)
            return rc;
        r[0] = kind;
        s[0] = value;
        return PNX_R_OK;
    }
    case PNX_TXW_TOML_CHECK: {
        const uint32_t before = st->region_used;
        size_t         want = pnx_toml_check_room(tn);
        const size_t   room = st->region_len - st->region_used;
        if (want > room)
            want = room;
        uint8_t *mem = want ? pnx_region_alloc(st, want) : NULL;
        rc = mem ? pnx_toml_check(tb, tn, mem, want) : 2;
        pnx_region_give_back(st, before);
        if (rc != 0) {
            st->fail = rc == 1 ? PINAX_ERR_FORMAT : PINAX_ERR_FULL;
            return PNX_R_FAILED;
        }
        return PNX_R_OK;
    }
    case PNX_TXW_TOML_AT:
        st->charge += first.length;
        rc = pnx_toml_at(tb, tn, pnx_view_bytes(st, first), first.length, &kind, &a, &b);
        if (rc <= 0) {
            st->fail = rc == 0 ? PINAX_ERR_NOT_FOUND : PINAX_ERR_FORMAT;
            return PNX_R_FAILED;
        }
        if ((rc = pnx_text_toml_value(st, &value, text, kind, a, b)) != PNX_R_OK)
            return rc;
        r[0] = kind;
        s[0] = value;
        return PNX_R_OK;
    case PNX_TXW_TOML_NEXT:
        rc = pnx_toml_next(tb, tn, &kind, &a, &b, &c, &d, &past);
        if (rc <= 0) {
            st->fail = rc == 0 ? PINAX_ERR_NOT_FOUND : PINAX_ERR_FORMAT;
            return PNX_R_FAILED;
        }
        key = pnx_text_slice(text, a, b);
        if ((rc = pnx_text_toml_value(st, &value, text, kind, c, d)) != PNX_R_OK)
            return rc;
        r[0] = kind;
        s[0] = key;
        s[1] = value;
        s[2] = pnx_text_slice(text, past, tn - past);
        return PNX_R_OK;
    case PNX_TXW_MD_NEXT: {
        int level = 0;
        if (!pnx_md_next(tb, tn, &kind, &level, &a, &b, &past)) {
            st->fail = PINAX_ERR_NOT_FOUND;
            return PNX_R_FAILED;
        }
        r[0] = kind;
        r[1] = level;
        s[0] = pnx_text_slice(text, a, b);
        s[1] = pnx_text_slice(text, past, tn - past);
        return PNX_R_OK;
    }
    case PNX_TXW_JSON_ENTER_A: case PNX_TXW_JSON_ENTER_O: {
        pnx_scell out;
        if ((rc = pnx_json_enter(st, first, text, OP_C(w) == PNX_TXW_JSON_ENTER_O, &out)) != PNX_R_OK)
            return rc;
        s[0] = out;
        return PNX_R_OK;
    }
    case PNX_TXW_JSON_ITEM: case PNX_TXW_JSON_MEMBER: {
        const bool member = OP_C(w) == PNX_TXW_JSON_MEMBER;
        pnx_scell  after = {0}, k = {0}, v = {0};
        int        kd = 0;
        if ((rc = pnx_json_element(st, text, member, &kd, &k, &v, &after)) != PNX_R_OK)
            return rc;
        r[0] = kd;
        if (member) {
            s[0] = k;
            s[1] = v;
            s[2] = after;
        } else {
            s[0] = v;
            s[1] = after;
        }
        return PNX_R_OK;
    }
    case PNX_TXW_ARGS_LEN: {
        uint32_t count = 0;
        if (first.length >= 8)
            __builtin_memcpy(&count, pnx_view_bytes(st, first), 4);
        if (first.length < 8 || count == 0 || count > PNX_ARG_MAX || first.length < 8 + 16ull * count) {
            st->fail = PINAX_ERR_FORMAT;
            return PNX_R_FAILED;
        }
        r[0] = count;
        return PNX_R_OK;
    }
    case PNX_TXW_ARGS_KIND: case PNX_TXW_ARGS_INT: case PNX_TXW_ARGS_BOOL: case PNX_TXW_ARGS_STR: case PNX_TXW_ARGS_DEC:
    case PNX_TXW_ARGS_FLOAT: {
        const uint8_t *slot;
        if ((rc = pnx_arg_slot(st, first, r[0], &slot)) != PNX_R_OK)
            return rc;
        int64_t  payload;
        uint32_t length;
        __builtin_memcpy(&length, slot + 4, 4);
        __builtin_memcpy(&payload, slot + 8, 8);
        const uint32_t want = OP_C(w) == PNX_TXW_ARGS_INT ? PNX_ARG_INT : OP_C(w) == PNX_TXW_ARGS_BOOL ? PNX_ARG_BOOL
                            : OP_C(w) == PNX_TXW_ARGS_STR ? PNX_ARG_STR : OP_C(w) == PNX_TXW_ARGS_DEC ? PNX_ARG_DEC
                            : OP_C(w) == PNX_TXW_ARGS_FLOAT ? PNX_ARG_FLOAT : 0;
        if (OP_C(w) == PNX_TXW_ARGS_KIND) {
            r[0] = slot[0];
            return PNX_R_OK;
        }
        if (slot[0] != want || (want == PNX_ARG_DEC && (int64_t)slot[1] != r[1])) {
            st->fail = PINAX_ERR_FORMAT;
            return PNX_R_FAILED;
        }
        if (want == PNX_ARG_STR) {
            if (payload < 0 || (uint64_t)payload + length > first.length) {
                st->fail = PINAX_ERR_FORMAT;
                return PNX_R_FAILED;
            }
            s[0] = (pnx_scell){first.segment, length, first.offset + (uint64_t)payload};
            return PNX_R_OK;
        }
        r[0] = want == PNX_ARG_BOOL ? payload != 0 : payload;
        return PNX_R_OK;
    }
    default: break;
    }
    if (!buffered)
        return PINAX_ERR_STATE;
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const uint64_t    len0 = pnx_buffer_len(g);
    uint8_t *const    out = g->ptr + 8 + len0;
    const uint64_t    room = g->capacity - len0;
    uint32_t          res;
    switch (OP_C(w)) {
    case PNX_TXW_JSON_MINIFY: res = pnx_json_minify(tb, tn, out, room); break;
    case PNX_TXW_JSON_PRETTY:
        if (r[0] < 0 || r[0] > 16)
            return PINAX_ERR_RANGE;
        res = pnx_json_pretty(tb, tn, (uint32_t)r[0], out, room);
        break;
    case PNX_TXW_TOML_SET:
    case PNX_TXW_TOML_REMOVE: {
        const bool     set = OP_C(w) == PNX_TXW_TOML_SET;
        const uint32_t vlen = set ? s[2].length : 0;
        st->charge += first.length + vlen;
        const uint32_t before = st->region_used;
        size_t         want = pnx_toml_write_room(tn, (vlen + first.length) * 6u + 64u);
        if (want > st->region_len - st->region_used)
            want = st->region_len - st->region_used;
        uint8_t *mem = want ? pnx_region_alloc(st, want) : NULL;
        uint32_t wrote = 0;
        int      rc2 = 2;
        if (mem) {
            const uint8_t *pb = pnx_view_bytes(st, first);
            rc2 = set ? pnx_toml_set(tb, tn, pb, first.length, (int)r[0], pnx_view_bytes(st, s[2]), vlen, out, room, &wrote, mem, want)
                      : pnx_toml_remove(tb, tn, pb, first.length, out, room, &wrote, mem, want);
        }
        pnx_region_give_back(st, before);
        if (rc2 == 3) {
            st->fail = PINAX_ERR_NOT_FOUND;
            return PNX_R_FAILED;
        }
        res = rc2 == 0 ? wrote : rc2 == 2 ? PNX_TXT_FULL : PNX_TXT_BAD;
        break;
    }
    case PNX_TXW_MD_HTML: res = pnx_md_html(tb, tn, out, room); break;
    case PNX_TXW_MD_INLINE: res = pnx_md_inline(tb, tn, out, room); break;
    default: return PINAX_ERR_STATE;
    }
    if (res >= PNX_TXT_BAD) {
        st->fail = res == PNX_TXT_FULL ? PINAX_ERR_FULL : PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    st->charge += res;
    const uint64_t now = len0 + res;
    __builtin_memcpy(g->ptr, &now, 8);
    return PNX_R_OK;
}
PNX_OP(TXT) { return pnx_text_exec(st, R, S, w, x, false); }
PNX_OP(TXTF) { return pnx_text_exec(st, R, S, w, x, false); }
PNX_OP(TXTW) { return pnx_text_exec(st, R, S, w, x, true); }
PNX_OP(TXTWF) { return pnx_text_exec(st, R, S, w, x, true); }

PNX_OP(POOLNX) { // the next live row from slot R[A] on; PNX_R_FAILED when none is left
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const uint8_t    *meta = g->ptr + (size_t)g->capacity * g->elem_bytes;
    const uint64_t    from = (uint64_t)R[OP_A(w)];
    uint64_t          slot = from;
    for (; slot < g->capacity; ++slot) {
        uint32_t generation;
        __builtin_memcpy(&generation, meta + slot * 8, 4);
        if (generation & 1u) { // odd: handed out
            R[OP_B(w)] = (int64_t)((uint64_t)generation << 32 | (slot + 1u));
            R[OP_A(w)] = (int64_t)slot + 1;
            st->charge += (slot - from) * 8; // the 8 bytes of every free slot passed over, as bytes scanned
            return PNX_R_OK;
        }
    }
    if (from < g->capacity)
        st->charge += (g->capacity - from) * 8;
    R[OP_A(w)] = g->capacity;
    return PNX_R_FAILED;
}

// ---- more string words --------------------------------------------------------------------

PNX_INLINE int pnx_cut(pinax_state *st, pnx_scell *S, uint32_t w, bool must) {
    pnx_scell *head = &S[OP_A(w)], *sep = &S[OP_B(w)];
    const uint32_t at = pnx_find(pnx_view_bytes(st, *head), head->length, pnx_view_bytes(st, *sep), sep->length);
    if (at == UINT32_MAX) {
        if (must) {
            st->fail = PINAX_ERR_NOT_FOUND;
            return PNX_R_FAILED;
        }
        *sep = (pnx_scell){PNX_SEG_EMPTY, 0, 0};
        return PNX_R_OK;
    }
    const pnx_scell tail = {head->segment, head->length - at - sep->length, head->offset + at + sep->length};
    head->length = at;
    *sep = tail;
    return PNX_R_OK;
}
PNX_OP(SCUTS) { return pnx_cut(st, S, w, false); }
PNX_OP(SCUTSF) { return pnx_cut(st, S, w, true); }
PNX_OP(STRIM) {
    pnx_scell s = S[OP_B(w)];
    const uint8_t *bytes = pnx_view_bytes(st, s);
    uint32_t from = 0, to = s.length;
    if (OP_C(w) & 1u)
        while (from < to && pnx_is_space(bytes[from]))
            ++from;
    if (OP_C(w) & 2u)
        while (to > from && pnx_is_space(bytes[to - 1]))
            --to;
    S[OP_A(w)] = (pnx_scell){s.segment, to - from, s.offset + from};
    return PNX_R_OK;
}
PNX_OP(SLINE) { // PNX_R_FAILED: no line is left. A final line break does not start an empty line.
    pnx_scell *rest = &S[OP_A(w)];
    if (rest->length == 0)
        return PNX_R_FAILED;
    const uint8_t *bytes = pnx_view_bytes(st, *rest);
    const uint32_t at = pnx_find_byte(bytes, rest->length, '\n');
    uint32_t n = at == UINT32_MAX ? rest->length : at;
    st->charge += n;
    const uint32_t used = at == UINT32_MAX ? rest->length : at + 1;
    if (at != UINT32_MAX && n > 0 && bytes[n - 1] == '\r')
        --n;
    S[OP_B(w)] = (pnx_scell){rest->segment, n, rest->offset};
    rest->offset += used;
    rest->length -= used;
    return PNX_R_OK;
}
PNX_OP(SNEXTS) { // like SNEXT, with a separator string; an empty separator never matches
    pnx_scell *rest = &S[OP_A(w)];
    if (rest->segment == PNX_SEG_DONE)
        return PNX_R_FAILED;
    const pnx_scell sep = S[OP_C(w)];
    const uint32_t at = sep.length ? pnx_find(pnx_view_bytes(st, *rest), rest->length, pnx_view_bytes(st, sep), sep.length)
                                   : UINT32_MAX;
    st->charge += at != UINT32_MAX ? at : rest->length;
    if (at != UINT32_MAX) {
        S[OP_B(w)] = (pnx_scell){rest->segment, at, rest->offset};
        rest->offset += at + sep.length;
        rest->length -= at + sep.length;
    } else {
        S[OP_B(w)] = *rest;
        *rest = PNX_SNEXT_DONE;
    }
    return PNX_R_OK;
}
PNX_OP(SFINDL) {
    const pnx_scell hay = S[OP_B(w)], part = S[OP_C(w)];
    const uint32_t at = pnx_find_last(pnx_view_bytes(st, hay), hay.length, pnx_view_bytes(st, part), part.length);
    if (at == UINT32_MAX) {
        st->fail = PINAX_ERR_NOT_FOUND;
        return PNX_R_FAILED;
    }
    R[OP_A(w)] = at;
    return PNX_R_OK;
}
PNX_OP(SCMP) {
    const pnx_scell a = S[OP_B(w)], b = S[OP_C(w)];
    const uint32_t n = a.length < b.length ? a.length : b.length;
    const int c = n ? __builtin_memcmp(pnx_view_bytes(st, a), pnx_view_bytes(st, b), n) : 0;
    R[OP_A(w)] = c < 0 ? -1 : c > 0 ? 1 : a.length < b.length ? -1 : a.length > b.length;
    return PNX_R_OK;
}

// Digits of `value` in base 16 or 2 (as an unsigned number), without leading zeros.
PNX_INLINE uint32_t pnx_digits(uint64_t value, uint32_t shift, uint8_t out[64]) {
    uint8_t reversed[64];
    uint32_t n = 0;
    do {
        reversed[n++] = (uint8_t)"0123456789abcdef"[value & ((1u << shift) - 1u)];
        value >>= shift;
    } while (value);
    for (uint32_t k = 0; k < n; ++k)
        out[k] = reversed[n - 1 - k];
    return n;
}
// Appends `n` bytes after `pad` copies of `fill`.
PNX_INLINE int pnx_append_padded(pinax_state *st, pnx_scell *cell, const uint8_t *bytes, uint32_t n, int64_t width,
                                 uint8_t fill, bool right) {
    if (width < 0 || width > UINT32_MAX)
        return PINAX_ERR_RANGE;
    uint32_t pad = (uint64_t)width > n ? (uint32_t)width - n : 0;
    int r = PNX_R_OK;
    if (right)
        r = pnx_region_append(st, cell, bytes, n);
    for (; r == PNX_R_OK && pad; --pad)
        r = pnx_region_append(st, cell, &fill, 1);
    if (!right && r == PNX_R_OK)
        r = pnx_region_append(st, cell, bytes, n);
    return r;
}
PNX_OP(RCATX) {
    uint8_t digits[64];
    const uint32_t n = pnx_digits((uint64_t)R[OP_B(w)], OP_C(w) ? 1 : 4, digits);
    return pnx_region_append(st, &S[OP_A(w)], digits, n);
}
PNX_OP(RCATXW) {
    uint8_t digits[64];
    const uint32_t n = pnx_digits((uint64_t)R[OP_B(w)], 4, digits);
    return pnx_append_padded(st, &S[OP_A(w)], digits, n, R[OP_C(w)], '0', false);
}
PNX_OP(RCATW) { // a minus sign stays in front of the zeros
    uint8_t digits[24];
    const uint32_t n = pnx_format_int(R[OP_B(w)], digits);
    if (n && digits[0] == '-') {
        const int r = pnx_region_append(st, &S[OP_A(w)], digits, 1);
        const int64_t width = R[OP_C(w)];
        return r != PNX_R_OK ? r : pnx_append_padded(st, &S[OP_A(w)], digits + 1, n - 1, width > 0 ? width - 1 : width, '0', false);
    }
    return pnx_append_padded(st, &S[OP_A(w)], digits, n, R[OP_C(w)], '0', false);
}
PNX_OP(RCATU) { // a u64 as an unsigned number (RFC-0025)
    uint8_t digits[24];
    const uint32_t n = pnx_format_uint((uint64_t)R[OP_B(w)], digits);
    return pnx_region_append(st, &S[OP_A(w)], digits, n);
}
PNX_OP(RCATUW) {
    uint8_t digits[24];
    const uint32_t n = pnx_format_uint((uint64_t)R[OP_B(w)], digits);
    return pnx_append_padded(st, &S[OP_A(w)], digits, n, R[OP_C(w)], '0', false);
}
PNX_OP(RPADL) {
    const pnx_scell s = S[OP_B(w)];
    return pnx_append_padded(st, &S[OP_A(w)], pnx_view_bytes(st, s), s.length, R[OP_C(w)], ' ', false);
}
PNX_OP(RPADR) {
    const pnx_scell s = S[OP_B(w)];
    return pnx_append_padded(st, &S[OP_A(w)], pnx_view_bytes(st, s), s.length, R[OP_C(w)], ' ', true);
}

// ---- the module ptn (RFC-0016 S3) ------------------------------------------------------------

PNX_INLINE pnx_ptn_found *pnx_ptn_now(pinax_state *st) {
    return st->task ? &st->task->ptn : &st->ptn;
}
// The first match in `s` at or after `from`, its captures kept for ptn.capture as views of s.
// PNX_R_OK found, PNX_R_FAILED none, or a fault: a malformed pattern, or one that went back
// too often.
PNX_INLINE int pnx_ptn_run(pinax_state *st, pnx_scell s, uint32_t from, pnx_scell pat, pnx_ptn_caps *caps) {
    uint64_t  steps = 0;
    const int r = pnx_ptn_find(pnx_view_bytes(st, s), s.length, from, pnx_view_bytes(st, pat), pat.length, caps, &steps);
    st->charge += steps;
    if (r < 0)
        return r == -1 ? PINAX_ERR_FORMAT : PINAX_ERR_DEPTH;
    if (!r)
        return PNX_R_FAILED;
    pnx_ptn_found *f = pnx_ptn_now(st);
    f->cap[0] = (pnx_scell){s.segment, caps->len, s.offset + caps->at};
    for (uint32_t k = 0; k < caps->n; ++k)
        f->cap[k + 1] = (pnx_scell){s.segment, caps->clen[k], s.offset + caps->start[k]};
    f->n = 1 + caps->n;
    return PNX_R_OK;
}
PNX_OP(PMATCH) {
    pnx_ptn_caps caps;
    const int    r = pnx_ptn_run(st, S[OP_B(w)], 0, S[OP_C(w)], &caps);
    if (r == PNX_R_OK)
        S[OP_A(w)] = pnx_ptn_now(st)->cap[0];
    else if (r == PNX_R_FAILED)
        st->fail = PINAX_ERR_NOT_FOUND;
    return r;
}
// Capture R[B] of the last match (0: the whole match); none such is a fault.
PNX_OP(PCAP) {
    const pnx_ptn_found *f = pnx_ptn_now(st);
    const int64_t        k = R[OP_B(w)];
    if (k < 0 || (uint64_t)k >= f->n)
        return PINAX_ERR_RANGE;
    S[OP_A(w)] = f->cap[k];
    return PNX_R_OK;
}
// A: what is left to search; B: the next match. An empty match moves on by a byte.
PNX_OP(PNEXT) {
    pnx_scell *rest = &S[OP_A(w)];
    if (rest->segment == PNX_SEG_DONE)
        return PNX_R_FAILED;
    pnx_ptn_caps caps;
    const int    r = pnx_ptn_run(st, *rest, 0, S[OP_C(w)], &caps);
    if (r != PNX_R_OK) {
        if (r == PNX_R_FAILED)
            *rest = PNX_SNEXT_DONE;
        return r;
    }
    S[OP_B(w)] = pnx_ptn_now(st)->cap[0];
    uint32_t past = caps.at + caps.len;
    const pnx_scell pat = S[OP_C(w)];
    if ((caps.len == 0 && past == rest->length) || (pat.length && pnx_view_bytes(st, pat)[0] == '^')) {
        // nothing after an empty match at the end; an anchored pattern matches once, at the start
        *rest = PNX_SNEXT_DONE;
        return PNX_R_OK;
    }
    if (caps.len == 0)
        ++past;
    rest->offset += past;
    rest->length -= past;
    return PNX_R_OK;
}
// A new str in the region: B with every match of pattern C replaced by the str in register x,
// where %0 is the match, %1 to %9 its captures and %% a %.
PNX_OP(PREPL) {
    const pnx_scell s = S[OP_B(w)], pat = S[OP_C(w)], with = S[x];
    const uint8_t  *bytes = pnx_view_bytes(st, s), *to = pnx_view_bytes(st, with);
    pnx_scell       out = {PNX_SEG_REGION, 0, st->region_used};
    uint32_t        at = 0;
    while (at <= s.length) {
        pnx_ptn_caps caps;
        const int    r = pnx_ptn_run(st, s, at, pat, &caps);
        if (r == PNX_R_FAILED)
            break;
        if (r != PNX_R_OK)
            return r;
        int e = pnx_region_append(st, &out, bytes + at, caps.at - at);
        for (uint32_t k = 0; e == PNX_R_OK && k < with.length; ++k) {
            if (to[k] != '%' || k + 1 == with.length) {
                e = pnx_region_append(st, &out, to + k, 1);
                continue;
            }
            const uint8_t d = to[++k];
            if (d >= '0' && d <= '9' && (uint32_t)(d - '0') <= caps.n) {
                const uint32_t from = d == '0' ? caps.at : caps.start[d - '1'], n = d == '0' ? caps.len : caps.clen[d - '1'];
                e = pnx_region_append(st, &out, bytes + from, n);
            } else if (d == '%') {
                e = pnx_region_append(st, &out, to + k, 1);
            } else {
                e = pnx_region_append(st, &out, to + k - 1, 2);
            }
        }
        if (e != PNX_R_OK)
            return e;
        at = caps.at + caps.len;
        if (pat.length && pnx_view_bytes(st, pat)[0] == '^') // anchored: only at the start, as in Lua's gsub
            break;
        if (caps.len == 0) { // an empty match: the byte after it is kept and the search moves on
            if (at < s.length && (e = pnx_region_append(st, &out, bytes + at, 1)) != PNX_R_OK)
                return e;
            ++at;
        }
    }
    if (at < s.length) {
        const int e = pnx_region_append(st, &out, bytes + at, s.length - at);
        if (e != PNX_R_OK)
            return e;
    }
    S[OP_A(w)] = out;
    return PNX_R_OK;
}

// ---- the module rex (RFC-0011, RFC-0016 S4) ----------------------------------------------

// A search with the program in view `re`: its work lies at the end of the region, out of reach
// of what is built there meanwhile, and is given back after. PNX_R_OK (the groups in `found`
// and kept for the block parameters), PNX_R_FAILED none, or a fault: not a program (format),
// no room for the work (full).
PNX_INLINE int pnx_rex_run(pinax_state *st, pnx_scell s, uint32_t from, pnx_scell re, uint32_t found[2 + 2 * PNX_PTN_CAPS]) {
    const uint8_t *prog = pnx_view_bytes(st, re);
    const size_t   need = pnx_rex_work(prog, re.length);
    if (!need)
        return PINAX_ERR_FORMAT;
    const uint32_t end = st->region_len & ~7u, saved = st->region_len;
    if (need > end - st->region_used)
        return PINAX_ERR_FULL;
    st->region_len = (uint32_t)((end - need) & ~(size_t)7u);
    uint64_t  steps = 0;
    const int r = pnx_rex_search(prog, re.length, pnx_view_bytes(st, s), s.length, from, found, st->region + st->region_len,
                                 &steps);
    st->region_len = saved;
    st->charge += steps;
    if (r < 0)
        return PINAX_ERR_FORMAT;
    if (!r)
        return PNX_R_FAILED;
    pnx_ptn_found *f = pnx_ptn_now(st);
    const uint32_t groups = pnx_rex_groups(prog, re.length);
    for (uint32_t k = 0; k <= groups; ++k) {
        const uint32_t a = found[2 * k], b = found[2 * k + 1];
        f->cap[k] = a == PNX_REX_NONE || b == PNX_REX_NONE || b < a ? (pnx_scell){PNX_SEG_EMPTY, 0, 0}
                                                                     : (pnx_scell){s.segment, b - a, s.offset + a};
    }
    f->n = groups + 1;
    return PNX_R_OK;
}
PNX_INLINE uint32_t pnx_utf8_len(const uint8_t *b, uint32_t n);

// The bytes of one code point at the front of `p` (one when it is not a valid sequence).
PNX_INLINE uint32_t pnx_cp_len(const uint8_t *p, uint32_t n) {
    const uint32_t k = n ? pnx_utf8_len(p, n) : 0;
    return k ? k : 1;
}
PNX_OP(XMATCH) {
    uint32_t  found[2 + 2 * PNX_PTN_CAPS];
    const int r = pnx_rex_run(st, S[OP_B(w)], 0, S[OP_C(w)], found);
    if (r == PNX_R_OK)
        S[OP_A(w)] = pnx_ptn_now(st)->cap[0];
    else if (r == PNX_R_FAILED)
        st->fail = PINAX_ERR_NOT_FOUND;
    return r;
}
// A: the str in, what lies before the match out; B: the program in, the match out; C: after.
PNX_OP(XCUT) {
    uint32_t        found[2 + 2 * PNX_PTN_CAPS];
    const pnx_scell s = S[OP_A(w)];
    const int       r = pnx_rex_run(st, s, 0, S[OP_B(w)], found);
    if (r == PNX_R_FAILED)
        st->fail = PINAX_ERR_NOT_FOUND;
    if (r != PNX_R_OK)
        return r;
    S[OP_B(w)] = pnx_ptn_now(st)->cap[0];
    S[OP_A(w)] = (pnx_scell){s.segment, found[0], s.offset};
    S[OP_C(w)] = (pnx_scell){s.segment, s.length - found[1], s.offset + found[1]};
    return PNX_R_OK;
}
// The stems of rex go over the whole string C, from the place R[A] (past the end: done), so
// that ^, $ and \b see the bytes around; the program is in register x.
// After a match at m0..m1 the next search starts at m1, or a code point on after an empty one.
PNX_INLINE uint32_t pnx_rex_past(const pinax_state *st, pnx_scell s, uint32_t m0, uint32_t m1) {
    if (m1 > m0)
        return m1;
    return m1 >= s.length ? s.length + 1 : m1 + pnx_cp_len(pnx_view_bytes(st, s) + m1, s.length - m1);
}
// B: the next match (its groups kept for XCAPI). PNX_R_FAILED: none is left.
PNX_OP(XNEXT) {
    const pnx_scell s = S[OP_C(w)];
    const int64_t   at = R[OP_A(w)];
    if (at < 0 || at > (int64_t)s.length)
        return PNX_R_FAILED;
    uint32_t  found[2 + 2 * PNX_PTN_CAPS];
    const int r = pnx_rex_run(st, s, (uint32_t)at, S[x], found);
    if (r != PNX_R_OK) {
        if (r == PNX_R_FAILED)
            R[OP_A(w)] = (int64_t)s.length + 1;
        return r;
    }
    S[OP_B(w)] = pnx_ptn_now(st)->cap[0];
    R[OP_A(w)] = pnx_rex_past(st, s, found[0], found[1]);
    return PNX_R_OK;
}
// B: the next piece, from R[A] up to the next match (an empty match right at R[A] does not
// count); the last piece runs to the end.
PNX_OP(XSPLIT) {
    const pnx_scell s = S[OP_C(w)];
    const int64_t   at = R[OP_A(w)];
    if (at < 0 || at > (int64_t)s.length)
        return PNX_R_FAILED;
    uint32_t found[2 + 2 * PNX_PTN_CAPS];
    int      r = pnx_rex_run(st, s, (uint32_t)at, S[x], found);
    if (r == PNX_R_OK && found[1] <= found[0] && found[0] == at) { // empty right here: a code point on
        r = at < (int64_t)s.length
                ? pnx_rex_run(st, s, (uint32_t)at + pnx_cp_len(pnx_view_bytes(st, s) + at, s.length - (uint32_t)at), S[x], found)
                : PNX_R_FAILED;
    }
    if (r == PNX_R_FAILED) {
        S[OP_B(w)] = (pnx_scell){s.segment, s.length - (uint32_t)at, s.offset + (uint32_t)at};
        R[OP_A(w)] = (int64_t)s.length + 1;
        return PNX_R_OK;
    }
    if (r != PNX_R_OK)
        return r;
    S[OP_B(w)] = (pnx_scell){s.segment, found[0] - (uint32_t)at, s.offset + (uint32_t)at};
    R[OP_A(w)] = found[1] > found[0] ? found[1] : found[0];
    return PNX_R_OK;
}
// Group C of the last match (empty when it has no such group or the group took no part); C 10:
// the code point XSTEP kept after an empty match.
PNX_OP(XCAPI) {
    const pnx_ptn_found *f = pnx_ptn_now(st);
    S[OP_A(w)] = OP_C(w) == 10 ? f->skipped : OP_C(w) < f->n ? f->cap[OP_C(w)] : (pnx_scell){PNX_SEG_EMPTY, 0, 0};
    return PNX_R_OK;
}
// rex.replace_by, one match at a time. B: the text from R[A] to the next match of the program
// in register x in the whole string C (its groups kept). After an empty match the next code
// point is kept aside (XCAPI 10) and the search moves past it. PNX_R_FAILED: no match is left;
// what remains is C from R[A] on.
PNX_OP(XSTEP) {
    const pnx_scell s = S[OP_C(w)];
    const int64_t   at = R[OP_A(w)];
    pnx_ptn_found  *f = pnx_ptn_now(st);
    if (at < 0 || at > (int64_t)s.length)
        return PNX_R_FAILED;
    uint32_t  found[2 + 2 * PNX_PTN_CAPS];
    const int r = pnx_rex_run(st, s, (uint32_t)at, S[x], found);
    if (r != PNX_R_OK)
        return r;
    S[OP_B(w)] = (pnx_scell){s.segment, found[0] - (uint32_t)at, s.offset + (uint32_t)at};
    f->skipped = (pnx_scell){PNX_SEG_EMPTY, 0, 0};
    const uint32_t past = pnx_rex_past(st, s, found[0], found[1]);
    if (found[1] <= found[0] && found[1] < s.length)
        f->skipped = (pnx_scell){s.segment, past - found[1], s.offset + found[1]};
    R[OP_A(w)] = past;
    return PNX_R_OK;
}
// B, with every match of C replaced by the str in register x (\0 the match, \1 to \9 the groups,
// \\ a backslash), made in the region; B gets it and A the number of matches replaced.
PNX_OP(XREPL) {
    const pnx_scell s = S[OP_B(w)], re = S[OP_C(w)], with = S[x];
    const uint8_t  *bytes = pnx_view_bytes(st, s), *to = pnx_view_bytes(st, with);
    pnx_scell       out = {PNX_SEG_REGION, 0, st->region_used};
    uint32_t        at = 0;
    int64_t         count = 0;
    while (at <= s.length) {
        uint32_t  found[2 + 2 * PNX_PTN_CAPS];
        const int r = pnx_rex_run(st, s, at, re, found);
        if (r == PNX_R_FAILED)
            break;
        if (r != PNX_R_OK)
            return r;
        ++count;
        int e = pnx_region_append(st, &out, bytes + at, found[0] - at);
        for (uint32_t k = 0; e == PNX_R_OK && k < with.length; ++k) {
            if (to[k] != '\\' || k + 1 == with.length) {
                e = pnx_region_append(st, &out, to + k, 1);
                continue;
            }
            const uint8_t d = to[++k];
            const pnx_ptn_found *f = pnx_ptn_now(st);
            if (d >= '0' && d <= '9') {
                const pnx_scell g = (uint32_t)(d - '0') < f->n ? f->cap[d - '0'] : (pnx_scell){PNX_SEG_EMPTY, 0, 0};
                e = pnx_region_append(st, &out, pnx_view_bytes(st, g), g.length);
            } else if (d == '\\') {
                e = pnx_region_append(st, &out, to + k, 1);
            } else {
                e = pnx_region_append(st, &out, to + k - 1, 2);
            }
        }
        if (e != PNX_R_OK)
            return e;
        at = found[1] > found[0] ? found[1] : found[0];
        if (found[1] <= found[0]) { // an empty match: the code point after it is kept, the search moves on
            if (at >= s.length)
                break;
            const uint32_t n = pnx_cp_len(bytes + at, s.length - at);
            if ((e = pnx_region_append(st, &out, bytes + at, n)) != PNX_R_OK)
                return e;
            at += n;
        }
    }
    if (at < s.length) {
        const int e = pnx_region_append(st, &out, bytes + at, s.length - at);
        if (e != PNX_R_OK)
            return e;
    }
    S[OP_B(w)] = out;
    R[OP_A(w)] = count;
    return PNX_R_OK;
}
// A program made from the str B, in the region (8-byte aligned). PNX_R_FAILED: B is no pattern
// (format), or the region has no room (full).
PNX_OP(XCOMP) {
    const pnx_scell pat = S[OP_B(w)];
    const uint32_t  start = (st->region_used + 7u) & ~7u;
    if (start > st->region_len) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    const char    *why = NULL;
    uint32_t       at = 0;
    const uint32_t n = pnx_rex_compile(pnx_view_bytes(st, pat), pat.length, st->region + start, st->region_len - start, &why, &at);
    st->charge += pat.length;
    if (!n) {
        st->fail = why ? PINAX_ERR_FORMAT : PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    st->region_used = start + n;
    S[OP_A(w)] = (pnx_scell){PNX_SEG_REGION, n, start};
    return PNX_R_OK;
}

// ---- the modules json and csv (RFC-0016 S5) ------------------------------------------------

// The value R[A] fits width C. PNX_R_FAILED (format) otherwise: a number read from text.
PNX_OP(FITW) {
    if (pnx_fits_width(R[OP_A(w)], OP_C(w)))
        return PNX_R_OK;
    st->fail = PINAX_ERR_FORMAT;
    return PNX_R_FAILED;
}
// A: the kind of the next token of C; B: its value, a view (a string with escapes is decoded
// into the region); C: what follows it. PNX_R_FAILED: no token is left (not_found), or what
// follows is none (format).
PNX_OP(JNEXT) {
    pnx_scell     *rest = &S[OP_C(w)];
    const uint8_t *bytes = pnx_view_bytes(st, *rest);
    uint32_t       start = 0, len = 0, past = 0;
    bool           escaped = false;
    const int      kind = pnx_json_next(bytes, rest->length, &start, &len, &escaped, &past);
    st->charge += past;
    if (kind <= 0) {
        st->fail = kind == 0 ? PINAX_ERR_NOT_FOUND : PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    pnx_scell value = {rest->segment, len, rest->offset + start};
    if (escaped) {
        const uint32_t before = st->region_used;
        uint8_t       *copy = len ? pnx_region_alloc(st, len) : NULL;
        if (len && !copy)
            return PINAX_ERR_FULL;
        const uint32_t n = pnx_json_unescape(bytes + start, len, copy);
        if (n == UINT32_MAX) {
            pnx_region_give_back(st, before);
            st->fail = PINAX_ERR_FORMAT;
            return PNX_R_FAILED;
        }
        st->region_used = (uint32_t)(copy - st->region) + n;
        value = (pnx_scell){PNX_SEG_REGION, n, (uint64_t)(copy - st->region)};
    }
    R[OP_A(w)] = kind;
    S[OP_B(w)] = value;
    rest->offset += past;
    rest->length -= past;
    return PNX_R_OK;
}
// A: past one whole value. PNX_R_FAILED: none is left (not_found), or it is malformed (format).
PNX_OP(JSKIP) {
    pnx_scell *rest = &S[OP_A(w)];
    uint32_t   past = 0;
    const int  r = pnx_json_skip(pnx_view_bytes(st, *rest), rest->length, &past);
    st->charge += past;
    if (r <= 0) {
        st->fail = r == 0 ? PINAX_ERR_NOT_FOUND : PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    rest->offset += past;
    rest->length -= past;
    return PNX_R_OK;
}
// Whether a value written into a JSON buffer now needs a comma before it.
PNX_INLINE uint32_t pnx_json_comma(const pnx_global *g) {
    const uint64_t len = pnx_buffer_len(g);
    if (!len)
        return 0;
    const uint8_t last = g->ptr[8 + len - 1];
    return last != '{' && last != '[' && last != ':' && last != ',';
}
// B: what to write into buffer x: 1 { 2 } 3 [ 4 ] 7 the number R[A] 8 the bool R[A] 9 null.
PNX_OP(JPUTI) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const uint32_t    kind = OP_B(w);
    uint8_t           out[48]; // a comma, then a float takes up to 40
    uint32_t          n = 0;
    if (kind != PNX_JSON_OBJECT_END && kind != PNX_JSON_ARRAY_END && pnx_json_comma(g))
        out[n++] = ',';
    switch (kind) {
    case PNX_JSON_OBJECT: out[n++] = '{'; break;
    case PNX_JSON_OBJECT_END: out[n++] = '}'; break;
    case PNX_JSON_ARRAY: out[n++] = '['; break;
    case PNX_JSON_ARRAY_END: out[n++] = ']'; break;
    case PNX_JSON_NUMBER: n += pnx_format_int(R[OP_A(w)], out + n); break;
    case PNX_JSON_DEC + 0: case PNX_JSON_DEC + 1: case PNX_JSON_DEC + 2: case PNX_JSON_DEC + 3: case PNX_JSON_DEC + 4:
    case PNX_JSON_DEC + 5: case PNX_JSON_DEC + 6: case PNX_JSON_DEC + 7: case PNX_JSON_DEC + 8: case PNX_JSON_DEC + 9:
    case PNX_JSON_DEC + 10: case PNX_JSON_DEC + 11: case PNX_JSON_DEC + 12: case PNX_JSON_DEC + 13:
    case PNX_JSON_DEC + 14: case PNX_JSON_DEC + 15: case PNX_JSON_DEC + 16: case PNX_JSON_DEC + 17:
    case PNX_JSON_DEC + 18: n += pnx_format_dec(R[OP_A(w)], kind - PNX_JSON_DEC, out + n); break;
    case PNX_JSON_DEC + PNX_DEC_FLOAT: // JSON has no NaN and no infinity: range (D0113); pack checks before, put_float here
        if (((uint64_t)R[OP_A(w)] & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000)) {
            st->fail = PINAX_ERR_RANGE;
            return PNX_R_FAILED;
        }
        n += pnx_format_float(R[OP_A(w)], out + n);
        break;
    case PNX_JSON_BOOLEAN:
        __builtin_memcpy(out + n, R[OP_A(w)] ? "true" : "false", R[OP_A(w)] ? 4 : 5);
        n += R[OP_A(w)] ? 4 : 5;
        break;
    default: __builtin_memcpy(out + n, "null", 4); n += 4; break;
    }
    return pnx_buffer_append(st, g, out, n);
}
// B: 5 the key A (and a colon), 6 the string A, quoted, into buffer x.
PNX_OP(JPUTS) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const pnx_scell   s = S[OP_A(w)];
    uint64_t          len = pnx_buffer_len(g);
    const uint32_t    comma = pnx_json_comma(g), colon = OP_B(w) == PNX_JSON_KEY;
    uint8_t          *at = g->ptr + 8 + len;
    const uint64_t    room = g->capacity - len;
    st->charge += s.length;
    if (room < comma + colon) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    if (comma)
        at[0] = ',';
    const uint32_t n = pnx_json_quote(pnx_view_bytes(st, s), s.length, at + comma, room - comma - colon);
    if (n == UINT32_MAX) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    if (colon)
        at[comma + n] = ':';
    len += comma + n + colon;
    __builtin_memcpy(g->ptr, &len, 8);
    return PNX_R_OK;
}
// A: the rest of a CSV record or text; B: its next field (a quoted one with doubled quotes is
// decoded into the region). C 0: a stem over one record, done after its last field (a
// malformed quoted field is given as it stands, and ends it); C 1: a field that is not the last
// of its record; C 2: the last field of its record. PNX_R_FAILED: none is left, or (C 1, 2) the
// field is malformed or the record ends otherwise (format).
PNX_OP(CNEXT) {
    pnx_scell     *rest = &S[OP_A(w)];
    const uint32_t mode = OP_C(w);
    if (rest->segment == PNX_SEG_DONE)
        return PNX_R_FAILED;
    const uint8_t *bytes = pnx_view_bytes(st, *rest);
    uint32_t       start = 0, len = 0, past = 0;
    bool           doubled = false, last = false;
    const int      r = pnx_csv_field(bytes, rest->length, &start, &len, &doubled, &past, &last);
    st->charge += past;
    if (r < 0 || (mode == 1 && last) || (mode == 2 && !last)) {
        if (mode) {
            st->fail = PINAX_ERR_FORMAT;
            return PNX_R_FAILED;
        }
        S[OP_B(w)] = *rest; // as it stands
        *rest = PNX_SNEXT_DONE;
        return PNX_R_OK;
    }
    pnx_scell field = {rest->segment, len, rest->offset + start};
    if (doubled) { // "" becomes "
        uint8_t *copy = pnx_region_alloc(st, len);
        if (!copy)
            return PINAX_ERR_FULL;
        uint32_t n = 0;
        for (uint32_t k = 0; k < len; ++k) {
            copy[n++] = bytes[start + k];
            if (bytes[start + k] == '"')
                ++k;
        }
        st->region_used = (uint32_t)(copy - st->region) + n;
        field = (pnx_scell){PNX_SEG_REGION, n, (uint64_t)(copy - st->region)};
    }
    S[OP_B(w)] = field;
    if (mode == 0 && last) {
        *rest = PNX_SNEXT_DONE;
    } else {
        rest->offset += past;
        rest->length -= past;
    }
    return PNX_R_OK;
}
// A CSV field A into buffer x: a comma first unless it begins a line; quoted when it must be.
PNX_OP(CPUTS) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const pnx_scell   s = S[OP_A(w)];
    uint64_t          len = pnx_buffer_len(g);
    const uint32_t    comma = len && g->ptr[8 + len - 1] != '\n';
    const uint64_t    room = g->capacity - len;
    st->charge += s.length;
    if (room < comma) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    if (comma)
        g->ptr[8 + len] = ',';
    const uint32_t n = pnx_csv_quote(pnx_view_bytes(st, s), s.length, g->ptr + 8 + len + comma, room - comma);
    if (n == UINT32_MAX) {
        st->fail = PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    len += comma + n;
    __builtin_memcpy(g->ptr, &len, 8);
    return PNX_R_OK;
}
// B 0: the number R[A] as a CSV field; 1: the bool R[A]; 2: the end of the line.
PNX_OP(CPUTI) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const uint64_t    len = pnx_buffer_len(g);
    uint8_t           out[48]; // a comma, then a float takes up to 40
    uint32_t          n = 0;
    if (OP_B(w) == 2) {
        out[n++] = '\n';
    } else {
        if (len && g->ptr[8 + len - 1] != '\n')
            out[n++] = ',';
        if (OP_B(w) == 0) {
            n += pnx_format_int(R[OP_A(w)], out + n);
        } else if (OP_B(w) == 3 + PNX_DEC_FLOAT) { // a float: the shortest text, nan, inf, -inf
            n += pnx_format_float(R[OP_A(w)], out + n);
        } else if (OP_B(w) >= 3) { // a dec(B - 3)
            n += pnx_format_dec(R[OP_A(w)], OP_B(w) - 3, out + n);
        } else {
            __builtin_memcpy(out + n, R[OP_A(w)] ? "true" : "false", R[OP_A(w)] ? 4 : 5);
            n += R[OP_A(w)] ? 4 : 5;
        }
    }
    return pnx_buffer_append(st, g, out, n);
}

// ---- the modules hash and encode (RFC-0016 S1) ---------------------------------------------

PNX_OP(SHASH) {
    const pnx_scell s = S[OP_B(w)];
    R[OP_A(w)] = (int64_t)pnx_hash_kind(OP_C(w), pnx_view_bytes(st, s), s.length);
    st->charge += s.length;
    return PNX_R_OK;
}
// A, encoded or decoded as B says, appended to buffer x. PNX_R_FAILED: no room (full), or the
// text is not of the form (format); the buffer keeps what it held.
PNX_OP(BENC) {
    const pnx_global *g = &st->globals[PNX_GX(st, x)];
    const pnx_scell   s = S[OP_A(w)];
    uint64_t          len = pnx_buffer_len(g), n = 0;
    const int r = pnx_encode(OP_B(w), pnx_view_bytes(st, s), s.length, g->ptr + 8 + len, g->capacity - len, &n);
    st->charge += s.length + n;
    if (r) {
        st->fail = r == 1 ? PINAX_ERR_FULL : PINAX_ERR_FORMAT;
        return PNX_R_FAILED;
    }
    len += n;
    __builtin_memcpy(g->ptr, &len, 8);
    return PNX_R_OK;
}

// ---- the rest of the str module (RFC-0016 S0) ------------------------------------------------

// The length of the UTF-8 sequence that starts at bytes[0] (of n), or 0 when it is not a valid
// one: overlong forms, surrogates and values past U+10FFFF are not valid.
PNX_INLINE uint32_t pnx_utf8_len(const uint8_t *b, uint32_t n) {
    const uint8_t c = b[0];
    if (c < 0x80)
        return 1;
    const uint32_t len = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
    if (!len || len > n)
        return 0;
    for (uint32_t k = 1; k < len; ++k) {
        if ((b[k] & 0xc0) != 0x80)
            return 0;
    }
    if ((c == 0xe0 && b[1] < 0xa0) || (c == 0xed && b[1] > 0x9f) || (c == 0xf0 && b[1] < 0x90) || (c == 0xf4 && b[1] > 0x8f))
        return 0;
    return len;
}
// C 0: whether the str is valid UTF-8; C 1: its characters, a byte that starts no valid
// sequence counting as one
PNX_OP(SUTF) {
    const pnx_scell s = S[OP_B(w)];
    const uint8_t *b = pnx_view_bytes(st, s);
    int64_t count = 0, valid = 1;
    for (uint32_t at = 0; at < s.length; ++count) {
        const uint32_t n = pnx_utf8_len(b + at, s.length - at);
        valid &= n != 0;
        at += n ? n : 1;
    }
    st->charge += s.length;
    R[OP_A(w)] = OP_C(w) ? count : valid;
    return PNX_R_OK;
}
// The integer written in base R[C] (2 to 36; another base is a fault), with an optional '-'.
// PNX_R_FAILED: no digits, a byte that is no digit of the base, or too large.
PNX_OP(TOINTB) {
    const pnx_scell s = S[OP_B(w)];
    const int64_t base = R[OP_C(w)];
    if (base < 2 || base > 36)
        return PINAX_ERR_RANGE;
    const uint8_t *b = pnx_view_bytes(st, s);
    const bool minus = s.length && b[0] == '-';
    uint64_t value = 0;
    const uint64_t limit = minus ? (uint64_t)INT64_MAX + 1u : (uint64_t)INT64_MAX;
    st->charge += s.length;
    st->fail = PINAX_ERR_FORMAT;
    if (s.length == (uint32_t)minus)
        return PNX_R_FAILED;
    for (uint32_t k = minus; k < s.length; ++k) {
        const uint8_t c = b[k];
        const int64_t d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10
                        : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
        if (d >= base || value > (limit - (uint64_t)d) / (uint64_t)base)
            return PNX_R_FAILED;
        value = value * (uint64_t)base + (uint64_t)d;
    }
    R[OP_A(w)] = minus ? (int64_t)(0u - value) : (int64_t)value;
    return PNX_R_OK;
}
// Byte classes of str.span, numbered as the constants str.digit ... str.punct are.
PNX_INLINE bool pnx_in_class(uint8_t c, uint32_t class) {
    switch (class) {
    case 1: return c >= '0' && c <= '9';
    case 2: return (c | 0x20) >= 'a' && (c | 0x20) <= 'z';
    case 3: return (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
    case 4: return c == ' ' || (c >= '\t' && c <= '\r');
    case 5: return c >= 'A' && c <= 'Z';
    case 6: return c >= 'a' && c <= 'z';
    case 7: return (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f');
    case 8: return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
    default: return false;
    }
}
// A: the str in, its longest head of bytes of class C out; B: the rest
PNX_OP(SSPAN) {
    pnx_scell *head = &S[OP_A(w)];
    const uint8_t *b = pnx_view_bytes(st, *head);
    uint32_t n = 0;
    while (n < head->length && pnx_in_class(b[n], OP_C(w)))
        ++n;
    st->charge += n;
    S[OP_B(w)] = (pnx_scell){head->segment, head->length - n, head->offset + n};
    head->length = n;
    return PNX_R_OK;
}
// A: the rest of the str; B: its next character (a byte that starts no valid sequence is one).
// PNX_R_FAILED: none is left.
PNX_OP(SCHAR) {
    pnx_scell *rest = &S[OP_A(w)];
    if (rest->length == 0)
        return PNX_R_FAILED;
    const uint32_t valid = pnx_utf8_len(pnx_view_bytes(st, *rest), rest->length), n = valid ? valid : 1;
    S[OP_B(w)] = (pnx_scell){rest->segment, n, rest->offset};
    rest->offset += n;
    rest->length -= n;
    st->charge += n;
    return PNX_R_OK;
}
// A new str in the region: B in upper case (C 0) or lower case (C 1), ASCII letters only.
PNX_OP(RCASE) {
    const pnx_scell s = S[OP_B(w)];
    pnx_scell out = {PNX_SEG_REGION, 0, st->region_used};
    const int r = pnx_region_append(st, &out, pnx_view_bytes(st, s), s.length);
    if (r != PNX_R_OK)
        return r;
    uint8_t *b = st->region + out.offset;
    for (uint32_t k = 0; k < out.length; ++k) {
        if (OP_C(w) ? (b[k] >= 'A' && b[k] <= 'Z') : (b[k] >= 'a' && b[k] <= 'z'))
            b[k] ^= 0x20;
    }
    st->charge += s.length;
    S[OP_A(w)] = out;
    return PNX_R_OK;
}
// A new str in the region: B written R[C] times (a negative count is a fault).
PNX_OP(RREP) {
    const pnx_scell s = S[OP_B(w)];
    const int64_t times = R[OP_C(w)];
    if (times < 0)
        return PINAX_ERR_RANGE;
    pnx_scell out = {PNX_SEG_REGION, 0, st->region_used};
    for (int64_t k = 0; k < times && s.length; ++k) {
        const int r = pnx_region_append(st, &out, pnx_view_bytes(st, s), s.length);
        if (r != PNX_R_OK)
            return r;
    }
    st->charge += out.length;
    S[OP_A(w)] = out;
    return PNX_R_OK;
}

PNX_OP(RTOP) { R[OP_A(w)] = st->region_used; return PNX_R_OK; }
PNX_OP(RCUT) {
    const uint64_t top = (uint64_t)R[OP_A(w)];
    if (top > st->region_used || top < st->region_floor) // not below this run's part (a task's, a nested word's)
        return PINAX_ERR_RANGE;
    if (st->region_used > st->region_peak)
        st->region_peak = st->region_used;
    pnx_region_give_back(st, (uint32_t)top);
    return PNX_R_OK;
}
PNX_OP(RFREE) { R[OP_A(w)] = st->region_len - st->region_used; return PNX_R_OK; }

PNX_OP(SETFAIL) {
    st->fail = (pinax_err)OP_BX(w);
    PNX_FAIL_BEGINS(st);
    return PNX_R_OK;
}

// ---- the other integer words --------------------------------------------------------------

#define PNX_BIN(name, expr)                                                                        \
    PNX_OP(name) {                                                                                 \
        const int64_t a = R[OP_B(w)], b = R[OP_C(w)];                                              \
        (void)a, (void)b;                                                                          \
        R[OP_A(w)] = (expr);                                                                       \
        return PNX_R_OK;                                                                           \
    }
#define PNX_UN(name, expr)                                                                         \
    PNX_OP(name) {                                                                                 \
        const int64_t a = R[OP_B(w)];                                                              \
        R[OP_A(w)] = (expr);                                                                       \
        return PNX_R_OK;                                                                           \
    }

PNX_INLINE int64_t pnx_sat(int64_t a, int64_t b, int op) {
    int64_t r;
    const bool over = op == 0 ? ckd_add(&r, a, b) : op == 1 ? ckd_sub(&r, a, b) : ckd_mul(&r, a, b);
    if (!over)
        return r;
    const bool negative = op == 0 ? a < 0 : op == 1 ? a < 0 : (a < 0) != (b < 0);
    return negative ? INT64_MIN : INT64_MAX;
}
// The upper 64 bits of the 128-bit product, from 32-bit halves (no wider type is assumed).
PNX_INLINE uint64_t pnx_umulhi(uint64_t a, uint64_t b) {
    const uint64_t al = (uint32_t)a, ah = a >> 32, bl = (uint32_t)b, bh = b >> 32;
    const uint64_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
    const uint64_t mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;
    return hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
}
PNX_INLINE int64_t pnx_mulhi(int64_t a, int64_t b) {
    uint64_t hi = pnx_umulhi((uint64_t)a, (uint64_t)b);
    if (a < 0)
        hi -= (uint64_t)b;
    if (b < 0)
        hi -= (uint64_t)a;
    return (int64_t)hi;
}

PNX_BIN(SATADD, pnx_sat(a, b, 0))
PNX_BIN(SATSUB, pnx_sat(a, b, 1))
PNX_BIN(SATMUL, pnx_sat(a, b, 2))
PNX_BIN(ROTL, (int64_t)((uint64_t)a << (b & 63) | (uint64_t)a >> ((64 - (b & 63)) & 63)))
PNX_BIN(ROTR, (int64_t)((uint64_t)a >> (b & 63) | (uint64_t)a << ((64 - (b & 63)) & 63)))
PNX_BIN(MULHI, pnx_mulhi(a, b))
PNX_BIN(UMULHI, (int64_t)pnx_umulhi((uint64_t)a, (uint64_t)b))
PNX_BIN(ULT, (uint64_t)a < (uint64_t)b)
PNX_BIN(ULE, (uint64_t)a <= (uint64_t)b)
PNX_OP(UDIV) {
    if (R[OP_C(w)] == 0)
        return PINAX_ERR_DIV_ZERO;
    R[OP_A(w)] = (int64_t)((uint64_t)R[OP_B(w)] / (uint64_t)R[OP_C(w)]);
    return PNX_R_OK;
}
PNX_OP(UMOD) {
    if (R[OP_C(w)] == 0)
        return PINAX_ERR_DIV_ZERO;
    R[OP_A(w)] = (int64_t)((uint64_t)R[OP_B(w)] % (uint64_t)R[OP_C(w)]);
    return PNX_R_OK;
}
PNX_OP(FDIV) { // rounds toward minus infinity
    const int64_t a = R[OP_B(w)], b = R[OP_C(w)];
    if (b == 0)
        return PINAX_ERR_DIV_ZERO;
    if (a == INT64_MIN && b == -1)
        return PINAX_ERR_OVERFLOW;
    const int64_t q = a / b;
    R[OP_A(w)] = (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
    return PNX_R_OK;
}
PNX_OP(FMOD) { // the remainder has the sign of the divisor
    const int64_t a = R[OP_B(w)], b = R[OP_C(w)];
    if (b == 0)
        return PINAX_ERR_DIV_ZERO;
    const int64_t r = b == -1 ? 0 : a % b;
    R[OP_A(w)] = (r != 0 && (r < 0) != (b < 0)) ? r + b : r;
    return PNX_R_OK;
}
PNX_OP(ABS) {
    const int64_t a = R[OP_B(w)];
    if (a == INT64_MIN)
        return PINAX_ERR_OVERFLOW;
    R[OP_A(w)] = a < 0 ? -a : a;
    return PNX_R_OK;
}
PNX_UN(BNOT, ~a)
PNX_UN(POPC, __builtin_popcountll((unsigned long long)a))
PNX_UN(CLZ, a == 0 ? 64 : __builtin_clzll((unsigned long long)a))
PNX_UN(CTZ, a == 0 ? 64 : __builtin_ctzll((unsigned long long)a))
PNX_UN(BSWAP, (int64_t)__builtin_bswap64((uint64_t)a))

// ---- the narrow integer types (RFC-0025) ---------------------------------------------------
//
// a and b are values of the type, held extended in 64 bits (a u64 as its bits). The result is
// the value when it is one of the type; else the fault (or, for NCHK, the failure) overflow.
// At a width below 64 the exact result of add, sub and mul fits in 64 bits, so the operation is
// done wide and the result tested; at u64 the test is the unsigned carry.
PNX_INLINE int pnx_narrow_arith(uint32_t fn, uint32_t width, int64_t a, int64_t b, int64_t *out) {
    const bool u64 = width == PNX_W_64;
    const uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    int64_t r;
    switch (fn) {
    case PNX_NA_ADD:
        r = (int64_t)(ua + ub);
        if (u64 ? (uint64_t)r < ua : !pnx_fits_width(r, width))
            return PINAX_ERR_OVERFLOW;
        break;
    case PNX_NA_SUB:
        r = (int64_t)(ua - ub);
        if (u64 ? ua < ub : !pnx_fits_width(r, width))
            return PINAX_ERR_OVERFLOW;
        break;
    case PNX_NA_MUL:
        r = (int64_t)(ua * ub);
        if (u64 ? pnx_umulhi(ua, ub) != 0 : !pnx_fits_width(r, width))
            return PINAX_ERR_OVERFLOW;
        break;
    case PNX_NA_DIV: case PNX_NA_MOD:
        if (b == 0)
            return PINAX_ERR_DIV_ZERO;
        if (u64)
            r = (int64_t)(fn == PNX_NA_DIV ? ua / ub : ua % ub);
        else if (a == pnx_width_min(width) && b == -1) { // the one quotient that does not fit (i8: -128 -1 div)
            if (fn == PNX_NA_DIV)
                return PINAX_ERR_OVERFLOW;
            r = 0;
        } else {
            r = fn == PNX_NA_DIV ? a / b : a % b;
        }
        break;
    case PNX_NA_WADD: r = pnx_wrap_width((int64_t)(ua + ub), width); break;
    case PNX_NA_WSUB: r = pnx_wrap_width((int64_t)(ua - ub), width); break;
    case PNX_NA_WMUL: r = pnx_wrap_width((int64_t)(ua * ub), width); break;
    case PNX_NA_SATADD: // below 64 bits the exact result is in r: the end it passed is the answer
        r = (int64_t)(ua + ub);
        if (u64 ? (uint64_t)r < ua : !pnx_fits_width(r, width))
            r = u64 ? -1 : (r < pnx_width_min(width) ? pnx_width_min(width) : pnx_width_max(width));
        break;
    case PNX_NA_SATSUB:
        r = (int64_t)(ua - ub);
        if (u64 ? ua < ub : !pnx_fits_width(r, width))
            r = u64 ? 0 : (r < pnx_width_min(width) ? pnx_width_min(width) : pnx_width_max(width));
        break;
    case PNX_NA_SATMUL:
        if (u64) {
            r = pnx_umulhi(ua, ub) != 0 ? -1 : (int64_t)(ua * ub);
        } else if (width == PNX_W_U32) { // the product of two u32 may pass 2^63: judged unsigned
            r = ua * ub > UINT32_MAX ? (int64_t)UINT32_MAX : (int64_t)(ua * ub);
        } else {
            r = (int64_t)(ua * ub); // exact: two values of at most 32 bits
            if (!pnx_fits_width(r, width))
                r = r < pnx_width_min(width) ? pnx_width_min(width) : pnx_width_max(width);
        }
        break;
    case PNX_NA_SHL: r = pnx_wrap_width((int64_t)(ua << (ub & 63)), width); break;
    default: return PINAX_ERR_FORMAT;
    }
    *out = r;
    return PNX_R_OK;
}
PNX_OP(NARITH) {
    int64_t r;
    const int e = pnx_narrow_arith(x & 0xffu, (x >> 8) & 0xffu, R[OP_B(w)], R[OP_C(w)], &r);
    if (e != PNX_R_OK)
        return e;
    R[OP_A(w)] = r;
    return PNX_R_OK;
}
PNX_OP(NCHK) {
    static const uint8_t fns[PNX_NC_COUNT] = {PNX_NA_ADD, PNX_NA_SUB, PNX_NA_MUL, PNX_NA_DIV};
    int64_t r;
    const int e = pnx_narrow_arith(fns[(x & 0xffu) % PNX_NC_COUNT], (x >> 8) & 0xffu, R[OP_B(w)], R[OP_C(w)], &r);
    if (e != PNX_R_OK) {
        st->fail = (pinax_err)e;
        return PNX_R_FAILED;
    }
    R[OP_A(w)] = r;
    return PNX_R_OK;
}
PNX_OP(NUN) {
    const uint32_t width = (x >> 8) & 0xffu, bits = 8u * pnx_width_bytes[width % PNX_W_COUNT];
    const int64_t  a = R[OP_B(w)];
    const uint64_t pattern = (uint64_t)a & (bits == 64 ? ~0ull : (1ull << bits) - 1); // the width's bits
    int64_t r;
    switch (x & 0xffu) {
    case PNX_NU_FIT: // from int or a narrower type: the value itself; into u64 it must not be negative
        if (width == PNX_W_64 ? a < 0 : !pnx_fits_width(a, width))
            return PINAX_ERR_OVERFLOW;
        r = a;
        break;
    case PNX_NU_FITU: // from u64: 2^63 and above is a negative pattern, outside every narrower type
        if (a < 0 || !pnx_fits_width(a, width))
            return PINAX_ERR_OVERFLOW;
        r = a;
        break;
    case PNX_NU_LOW: r = pnx_wrap_width(a, width); break;
    case PNX_NU_NOT: r = pnx_wrap_width(~a, width); break;
    case PNX_NU_POPC: r = __builtin_popcountll((unsigned long long)pattern); break;
    case PNX_NU_CLZ: r = pattern == 0 ? (int64_t)bits : __builtin_clzll((unsigned long long)pattern) - (64 - (int64_t)bits); break;
    case PNX_NU_CTZ: r = pattern == 0 ? (int64_t)bits : __builtin_ctzll((unsigned long long)pattern); break;
    case PNX_NU_BSWAP: r = pnx_wrap_width((int64_t)(__builtin_bswap64(pattern) >> (64 - bits)), width); break;
    default: return PINAX_ERR_FORMAT;
    }
    R[OP_A(w)] = r;
    return PNX_R_OK;
}

// float (RFC-0056, D0112): the bits of a binary64 in an int64. Each operation is one IEEE operation in an
// expression of its own, so no C compiler may fuse a product and a sum into one rounding (C23 6.5 (8):
// contraction is only within an expression); clang is told so as well. ISO C mode (-std=c23) also keeps
// GCC's default -ffp-contract=off and rounds excess precision away at each assignment.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif
// A NaN an operation makes is the one quiet NaN 0x7ff8000000000000, so that its bits are the same on every processor (x86 makes the
// sign bit 1, ARM 0).
#define PNX_FLOAT_NAN INT64_C(0x7ff8000000000000)
PNX_INLINE double pnx_f64(int64_t bits) {
    double d;
    __builtin_memcpy(&d, &bits, 8);
    return d;
}
PNX_INLINE int64_t pnx_f64_bits(double d) {
    int64_t bits;
    __builtin_memcpy(&bits, &d, 8);
    return bits;
}
PNX_INLINE bool pnx_f64_is_nan(int64_t bits) {
    return ((uint64_t)bits & ~(UINT64_C(1) << 63)) > UINT64_C(0x7ff0000000000000);
}
// The bits of a binary64 as an int64 that orders as D0113 says: -inf, the negatives, -0.0, +0.0, the positives,
// +inf, then every NaN (all equal, so a stable sort keeps their order). A negative float's other 63 bits are flipped.
PNX_INLINE int64_t pnx_float_order(int64_t bits) {
    if (pnx_f64_is_nan(bits))
        return INT64_MAX;
    return bits < 0 ? bits ^ INT64_MAX : bits;
}
PNX_INLINE int64_t pnx_f64_canonical(double d) {
    const int64_t bits = pnx_f64_bits(d);
    return pnx_f64_is_nan(bits) ? PNX_FLOAT_NAN : bits;
}
PNX_OP(FLOP) {
    const double a = pnx_f64(R[OP_B(w)]), b = pnx_f64(R[OP_C(w)]);
    int64_t r;
    switch (x) {
    case PNX_FL_ADD: r = pnx_f64_canonical(a + b); break;
    case PNX_FL_SUB: r = pnx_f64_canonical(a - b); break;
    case PNX_FL_MUL: r = pnx_f64_canonical(a * b); break;
    case PNX_FL_DIV: r = pnx_f64_canonical(a / b); break;
    case PNX_FL_EQ: r = a == b; break;
    case PNX_FL_LT: r = a < b; break;
    case PNX_FL_LE: r = a <= b; break;
    case PNX_FL_MIN: case PNX_FL_MAX:
        r = pnx_float_math2(x, R[OP_B(w)], R[OP_C(w)]);
        break;
    default: return PINAX_ERR_FORMAT;
    }
    R[OP_A(w)] = r;
    return PNX_R_OK;
}
PNX_OP(FLUN) {
    const int64_t a = R[OP_B(w)];
    int64_t r;
    switch (x) {
    case PNX_FU_NEG: r = (int64_t)((uint64_t)a ^ (UINT64_C(1) << 63)); break;
    case PNX_FU_ABS: r = (int64_t)((uint64_t)a & ~(UINT64_C(1) << 63)); break;
    case PNX_FU_FROM_INT: r = pnx_f64_bits((double)a); break;
    case PNX_FU_TO_INT: {
        const double d = pnx_f64(a); // [-2^63, 2^63): a NaN is neither
        if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0))
            return PINAX_ERR_OVERFLOW;
        r = (int64_t)d;
        break;
    }
    case PNX_FU_IS_NAN: r = pnx_f64_is_nan(a); break;
    case PNX_FU_IS_FINITE: r = ((uint64_t)a & UINT64_C(0x7ff0000000000000)) != UINT64_C(0x7ff0000000000000); break;
    case PNX_FU_ORDER_HI: r = pnx_float_order(a); break; // a NaN above everything: what maximum compares
    case PNX_FU_ORDER_LO: r = pnx_f64_is_nan(a) ? INT64_MIN : pnx_float_order(a); break; // below: minimum
    case PNX_FU_SQRT: case PNX_FU_FLOOR: case PNX_FU_CEIL: case PNX_FU_TRUNC: case PNX_FU_ROUND:
        r = pnx_float_math1(x, a);
        break;
    default: return PINAX_ERR_FORMAT;
    }
    R[OP_A(w)] = r;
    return PNX_R_OK;
}

#define PNX_CHK(name, call)                                                                        \
    PNX_OP(name) {                                                                                 \
        const int64_t a = R[OP_B(w)], b = R[OP_C(w)];                                              \
        int64_t r;                                                                                 \
        if (call) {                                                                                \
            st->fail = PINAX_ERR_OVERFLOW;                                                         \
            return PNX_R_FAILED;                                                                   \
        }                                                                                          \
        R[OP_A(w)] = r;                                                                            \
        return PNX_R_OK;                                                                           \
    }
PNX_CHK(CHKADD, ckd_add(&r, a, b))
PNX_CHK(CHKSUB, ckd_sub(&r, a, b))
PNX_CHK(CHKMUL, ckd_mul(&r, a, b))
PNX_OP(CHKDIV) { // fails on a zero divisor and on the one quotient that does not fit
    const int64_t a = R[OP_B(w)], b = R[OP_C(w)];
    if (b == 0 || (a == INT64_MIN && b == -1)) {
        st->fail = b == 0 ? PINAX_ERR_DIV_ZERO : PINAX_ERR_OVERFLOW;
        return PNX_R_FAILED;
    }
    R[OP_A(w)] = a / b;
    return PNX_R_OK;
}

// An index is an open-addressed table of rows (row number plus one; 0 is empty, all ones a
// removed entry). The keys are read from the rows themselves.
#define PNX_IX_GONE UINT32_MAX

// The key bytes of `row` (number plus one) for index `x`.
PNX_INLINE const uint8_t *pnx_index_key(const pinax_state *st, const pnx_global *x, uint32_t row, uint32_t *length,
                                        uint8_t scratch[8]) {
    const pnx_global *table = &st->globals[x->key & 0xfffu];
    const uint8_t *field = table->ptr + (size_t)(row - 1) * table->elem_bytes + ((x->key >> 12) & 0xfffu);
    if (x->key_is_str) {
        *length = field[0] <= (x->key >> 24) ? field[0] : x->key >> 24; // N at most, as FGETS
        return field + 1;
    }
    const int64_t v = pnx_load_width(field, x->key >> 24);
    __builtin_memcpy(scratch, &v, 8);
    *length = 8;
    return scratch;
}

// Finds the slot of a key. Returns the slot that holds it, or the slot where it would go
// (the first removed slot met, else the empty one) with *found false.
PNX_INLINE uint32_t pnx_index_find(const pinax_state *st, const pnx_global *x, const uint8_t *key, uint32_t length,
                                   bool *found) {
    const uint32_t mask = x->capacity - 1;
    uint32_t slot = (uint32_t)pnx_hash(st->hash_key, key, length) & mask, spare = UINT32_MAX;
    *found = false;
    for (uint32_t step = 0; step < x->capacity; ++step, slot = (slot + 1) & mask) {
        uint32_t row;
        __builtin_memcpy(&row, x->ptr + (size_t)slot * 4, 4);
        if (row == 0)
            return spare != UINT32_MAX ? spare : slot;
        if (row == PNX_IX_GONE) {
            if (spare == UINT32_MAX)
                spare = slot;
            continue;
        }
        uint32_t n;
        uint8_t  scratch[8];
        const uint8_t *have = pnx_index_key(st, x, row, &n, scratch);
        if (n == length && __builtin_memcmp(have, key, n) == 0) {
            *found = true;
            return slot;
        }
    }
    return spare; // every slot was used once; UINT32_MAX when none is free
}

// The table an index finds rows of.
PNX_INLINE const pnx_global *pnx_index_table(const pinax_state *st, const pnx_global *x) {
    return &st->globals[x->key & 0xfffu];
}

// The row an index slot holds (number plus one) as the value a register holds: for a pool, with the
// current generation of its slot (RFC-0038).
PNX_INLINE int64_t pnx_index_row(const pinax_state *st, const pnx_global *x, uint32_t row) {
    const pnx_global *t = pnx_index_table(st, x);
    if (t->kind != PNX_G_POOL)
        return row;
    uint32_t generation;
    __builtin_memcpy(&generation, t->ptr + (size_t)t->capacity * t->elem_bytes + (size_t)(row - 1) * 8, 4);
    return (int64_t)((uint64_t)generation << 32 | row);
}

PNX_INLINE int pnx_index_get(pinax_state *st, const pnx_global *x, const uint8_t *key, uint32_t length,
                             int64_t *out) {
    bool found;
    const uint32_t slot = pnx_index_find(st, x, key, length, &found);
    if (!found) {
        st->fail = PINAX_ERR_NOT_FOUND;
        return PNX_R_FAILED;
    }
    uint32_t row;
    __builtin_memcpy(&row, x->ptr + (size_t)slot * 4, 4);
    *out = pnx_index_row(st, x, row);
    return PNX_R_OK;
}
// A chosen index (RFC-0065): the loader could not see its key, so its kind is checked here.
#define PNX_IX_KEY_IS(g, str_key) if (x == PNX_GSELECTED && (g)->key_is_str != (str_key)) return PINAX_ERR_STATE
PNX_OP(IXGET) {
    PNX_IX_KEY_IS(&st->globals[st->gsel], false);
    uint8_t key[8];
    __builtin_memcpy(key, &R[OP_B(w)], 8);
    return pnx_index_get(st, &st->globals[PNX_GX(st, x)], key, 8, &R[OP_A(w)]);
}
PNX_OP(IXGETS) {
    PNX_IX_KEY_IS(&st->globals[st->gsel], true);
    const pnx_scell s = S[OP_B(w)];
    return pnx_index_get(st, &st->globals[PNX_GX(st, x)], pnx_view_bytes(st, s), s.length, &R[OP_A(w)]);
}
PNX_OP(IXHAS) {
    PNX_IX_KEY_IS(&st->globals[st->gsel], false);
    uint8_t key[8];
    __builtin_memcpy(key, &R[OP_B(w)], 8);
    bool found;
    (void)pnx_index_find(st, &st->globals[PNX_GX(st, x)], key, 8, &found);
    R[OP_A(w)] = found;
    return PNX_R_OK;
}
PNX_OP(IXHASS) {
    PNX_IX_KEY_IS(&st->globals[st->gsel], true);
    const pnx_scell s = S[OP_B(w)];
    bool found;
    (void)pnx_index_find(st, &st->globals[PNX_GX(st, x)], pnx_view_bytes(st, s), s.length, &found);
    R[OP_A(w)] = found;
    return PNX_R_OK;
}

// The row in register `value` as its number in the index's table (checked as every use of a row is).
PNX_INLINE int pnx_index_row_of(const pinax_state *st, const pnx_global *ix, int64_t value, uint32_t *row) {
    uint64_t at;
    const int bad = pnx_row_of(pnx_index_table(st, ix), value, &at);
    *row = (uint32_t)at + 1;
    return bad;
}

PNX_INLINE int pnx_index_put(pinax_state *st, const pnx_global *ix, uint32_t row) {
    uint32_t n;
    uint8_t  scratch[8];
    const uint8_t *key = pnx_index_key(st, ix, row, &n, scratch);
    bool found;
    const uint32_t slot = pnx_index_find(st, ix, key, n, &found);
    if (found || slot == UINT32_MAX) {
        st->fail = found ? PINAX_ERR_FAILED : PINAX_ERR_FULL;
        return PNX_R_FAILED;
    }
    __builtin_memcpy(ix->ptr + (size_t)slot * 4, &row, 4);
    return PNX_R_OK;
}
PNX_OP(IXPUT) {
    const pnx_global *ix = &st->globals[PNX_GX(st, OP_BX(w))];
    uint32_t row;
    const int bad = pnx_index_row_of(st, ix, R[OP_A(w)], &row);
    return bad ? bad : pnx_index_put(st, ix, row);
}

// Takes row (number plus one) out of index ix; nothing happens when it is not in it.
PNX_INLINE void pnx_index_drop(pinax_state *st, const pnx_global *ix, uint32_t row) {
    uint32_t n;
    uint8_t  scratch[8];
    const uint8_t *key = pnx_index_key(st, ix, row, &n, scratch);
    bool found;
    const uint32_t slot = pnx_index_find(st, ix, key, n, &found);
    if (found) {
        uint32_t have;
        __builtin_memcpy(&have, ix->ptr + (size_t)slot * 4, 4);
        if (have == row) {
            const uint32_t gone = PNX_IX_GONE;
            __builtin_memcpy(ix->ptr + (size_t)slot * 4, &gone, 4);
        }
    }
}
PNX_OP(IXDEL) {
    const pnx_global *ix = &st->globals[PNX_GX(st, OP_BX(w))];
    uint32_t row;
    const int bad = pnx_index_row_of(st, ix, R[OP_A(w)], &row);
    if (!bad)
        pnx_index_drop(st, ix, row);
    return bad;
}

PNX_INLINE void pnx_pool_give(pinax_state *st, uint32_t gi, uint64_t row) {
    pnx_global *g = &st->globals[gi];
    if (g->key) // the indexes over a pool come after it
        for (uint32_t j = gi + 1; j < st->head->n_globals; ++j)
            if (st->globals[j].kind == PNX_G_INDEX && (st->globals[j].key & 0xfffu) == gi)
                pnx_index_drop(st, &st->globals[j], (uint32_t)row + 1);
    uint8_t *meta = g->ptr + (size_t)g->capacity * g->elem_bytes + (size_t)row * 8;
    uint32_t generation;
    __builtin_memcpy(&generation, meta, 4);
    ++generation; // even: free
    __builtin_memcpy(meta, &generation, 4);
    __builtin_memcpy(meta + 4, &g->head, 4);
    g->head = (uint32_t)row + 1;
}
PNX_OP(IXPUTO) { // a row just taken: when it does not go in, it goes back to its pool
    const pnx_global *ix = &st->globals[PNX_GX(st, OP_BX(w))];
    if (OP_BX(w) == PNX_GSELECTED && st->globals[ix->key & 0xfffu].kind != PNX_G_POOL) // a chosen index (RFC-0065)
        return PINAX_ERR_STATE;
    uint32_t row;
    const int bad = pnx_index_row_of(st, ix, R[OP_A(w)], &row);
    if (bad)
        return bad;
    const int r = pnx_index_put(st, ix, row);
    if (r == PNX_R_FAILED)
        pnx_pool_give(st, ix->key & 0xfffu, row - 1);
    return r;
}

// ---- sorting (RFC-0030) -------------------------------------------------------------------
//
// A merge sort, stable: runs of 8 by insertion, then merged in rounds between the items and the
// spare room. An item is a cell of the collection sorted, or (str(N) cells) the number of a
// cell. What two items are compared by is their key: the item itself as an integer of `width`,
// or, from `rows` on, the bytes at `offset` in the row of `stride` bytes the item numbers.
typedef struct pnx_sortkey {
    const uint8_t *rows; // NULL: the item is its own key
    uint32_t       stride, offset;
    uint32_t       width; // a width code (PNX_W_*), or the N of a str(N) key
    uint32_t       flags; // PNX_SORT_*
} pnx_sortkey;

// Sorts the n items of `size` bytes (1, 2, 4 or 8) at `items` by key k, with as many bytes of
// spare room; PINAX_ERR_STATE for another size. Out of line, in pinax_vm.c: the dispatch loop
// should not carry it.
int pnx_sort_items(const pnx_sortkey *k, uint8_t *items, uint8_t *spare, uint32_t n, uint32_t size);

// The work area for a sort of `bytes`: the largest array marked PNX_GLOBAL_WORK (the compiler adds
// one to a load that sorts, of a cell for each cell the program may sort), or NULL.
PNX_INLINE uint8_t *pnx_sort_work(pinax_state *st, uint64_t bytes) {
    const uint32_t count = st->head->n_globals;
    uint32_t       k = st->sort_work;
    if (k >= count || !st->globals[k].work || (uint64_t)st->globals[k].capacity * 8 < bytes) {
        uint32_t most = 0;
        k = UINT32_MAX;
        for (uint32_t i = 0; i < count; ++i) {
            if (st->globals[i].work && st->globals[i].capacity > most)
                most = st->globals[i].capacity, k = i;
        }
        if (k == UINT32_MAX || (uint64_t)most * 8 < bytes)
            return NULL;
        st->sort_work = k;
    }
    return st->globals[k].ptr;
}

// n log n instructions (a step of the merge costs about what an instruction does), charged
// through the bytes the string words charge, 16 to an instruction.
PNX_INLINE void pnx_sort_charge(pinax_state *st, uint32_t n) {
    st->charge += (uint64_t)n * (uint32_t)(32 - __builtin_clz(n - 1)) * 16u;
}

PNX_OP(SORT) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    const uint32_t n = g->length, flags = OP_A(w);
    if (n < 2)
        return PNX_R_OK;
    if (n > 0x7fffffffu)
        return PINAX_ERR_FULL;
    uint8_t *work = pnx_sort_work(st, (uint64_t)n * 8);
    if (!work)
        return PINAX_ERR_FULL;
    pnx_sort_charge(st, n);
    if (!(flags & PNX_SORT_STR)) {
        const pnx_sortkey k = {NULL, 0, 0, g->width, flags};
        return pnx_sort_items(&k, g->ptr, work, n, g->elem_bytes);
    }
    // str(N) cells: their numbers are sorted, then the cells go to their places one cycle at a time
    const uint32_t elem = g->elem_bytes;
    if (elem == 0 || elem > 256)
        return PINAX_ERR_STATE;
    uint32_t *places = (uint32_t *)(void *)work;
    for (uint32_t i = 0; i < n; ++i)
        places[i] = i;
    const pnx_sortkey k = {g->ptr, elem, 0, elem - 1, flags};
    const int r = pnx_sort_items(&k, work, work + (size_t)n * 4, n, 4);
    if (r != PNX_R_OK)
        return r;
    uint8_t held[256];
    for (uint32_t start = 0; start < n; ++start) {
        if (places[start] & 0x80000000u)
            continue;
        __builtin_memcpy(held, g->ptr + (size_t)start * elem, elem);
        for (uint32_t at = start;;) {
            const uint32_t from = places[at];
            places[at] |= 0x80000000u;
            if (from == start) {
                __builtin_memcpy(g->ptr + (size_t)at * elem, held, elem);
                break;
            }
            __builtin_memcpy(g->ptr + (size_t)at * elem, g->ptr + (size_t)from * elem, elem);
            at = from;
        }
    }
    return PNX_R_OK;
}

PNX_OP(SORTBY) {
    pnx_global *g = &st->globals[PNX_GX(st, OP_BX(w))];
    const pnx_global *t = &st->globals[PNX_GF(st, x)];
    const uint32_t n = g->length;
    const uint64_t bias = OP_A(w) & PNX_SORT_ROWS ? 1 : 0; // rows hold their number plus one, none 0
    for (uint32_t i = 0; i < n; ++i) { // every cell a row of the table, before anything moves
        uint64_t row;
        __builtin_memcpy(&row, g->ptr + (size_t)i * 8, 8);
        if (t->kind == PNX_G_POOL) { // rows of a pool (RFC-0038): each still the one handed out
            uint64_t slot;
            const int bad = pnx_row_of(t, (int64_t)row, &slot);
            if (bad)
                return bad;
        } else if (row - bias >= t->length)
            return PINAX_ERR_RANGE;
    }
    if (n < 2)
        return PNX_R_OK;
    if (n > 0x7fffffffu)
        return PINAX_ERR_FULL;
    uint8_t *work = pnx_sort_work(st, (uint64_t)n * 8);
    if (!work)
        return PINAX_ERR_FULL;
    pnx_sort_charge(st, n);
    const pnx_sortkey k = {t->ptr, t->elem_bytes, (x >> 12) & 0xfffu, x >> 24, OP_A(w)};
    return pnx_sort_items(&k, g->ptr, work, n, 8);
}

PNX_OP(LMOD) { return pnx_list_mod(st, R, S, w, x); }

#endif // PINAX_OPS_H
