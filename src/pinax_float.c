// pinax_float.c - the cheap functions of float in module f (RFC-0056 phase 3, D0119, D0121) on proven's float_ops:
// exact or correctly rounded, the same bits on every build. They are called out of line from the instructions FLUN
// and FLOP, so that the interpreter's loop and the exported code stay small. exp, log, pow and the trigonometric
// functions are the host module math (src/host/pinax_math.c), which a host links or leaves out.
#include "pinax_internal.h"
#include "pinax_code.h"
#include "proven/float_ops.h"

#define FLT_QNAN INT64_C(0x7ff8000000000000)

static int64_t flt_bits(double d) {
    int64_t bits;
    __builtin_memcpy(&bits, &d, 8);
    return ((uint64_t)bits & ~(UINT64_C(1) << 63)) > UINT64_C(0x7ff0000000000000) ? FLT_QNAN : bits;
}

static double flt_of(int64_t bits) {
    double d;
    __builtin_memcpy(&d, &bits, 8);
    return d;
}

int64_t pnx_float_math1(uint32_t op, int64_t a) {
    const double x = flt_of(a);
    switch (op) {
    case PNX_FU_SQRT: return flt_bits(proven_float_sqrt(x));
    case PNX_FU_FLOOR: return flt_bits(proven_float_floor(x));
    case PNX_FU_CEIL: return flt_bits(proven_float_ceil(x));
    case PNX_FU_TRUNC: return flt_bits(proven_float_trunc(x));
    case PNX_FU_ROUND: return flt_bits(proven_float_round(x));
    default: return FLT_QNAN; // the loader refuses every other number
    }
}

int64_t pnx_float_math2(uint32_t op, int64_t a, int64_t b) {
    const double x = flt_of(a), y = flt_of(b);
    if (op != PNX_FL_MIN && op != PNX_FL_MAX)
        return FLT_QNAN;
    if (proven_float_is_nan(x) || proven_float_is_nan(y)) // a NaN when either is one (D0119); fmin would give the number
        return FLT_QNAN;
    return flt_bits(op == PNX_FL_MIN ? proven_float_fmin(x, y) : proven_float_fmax(x, y));
}
