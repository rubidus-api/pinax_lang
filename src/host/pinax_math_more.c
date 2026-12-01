// pinax_math_more.c - the extension of the host module math (RFC-0060): asin, acos, atan, log2, log10, fmod, modf and
// pi. A file and a registration of its own, so that a host with the seven functions of pinax_math.c links none of it.
#include "pinax_host.h"
#include "proven/float_math.h"
#include "proven/float_ops.h"

static double mtm_of(int64_t bits) {
    double d;
    __builtin_memcpy(&d, &bits, 8);
    return d;
}
static int64_t mtm_bits(double d) {
    int64_t bits;
    __builtin_memcpy(&bits, &d, 8);
    return ((uint64_t)bits & ~(UINT64_C(1) << 63)) > UINT64_C(0x7ff0000000000000) ? INT64_C(0x7ff8000000000000) : bits;
}
#define MTM_ONE(name, fn)                                                                          \
    static pinax_err name(pinax_call *call, void *user, const pinax_args *args) {                  \
        (void)call, (void)user;                                                                    \
        args->ri[0] = mtm_bits(fn(mtm_of(args->i[0])));                                            \
        return PINAX_OK;                                                                           \
    }
MTM_ONE(mtm_asin, proven_float_asin)
MTM_ONE(mtm_acos, proven_float_acos)
MTM_ONE(mtm_atan, proven_float_atan)
MTM_ONE(mtm_log2, proven_float_log2)
MTM_ONE(mtm_log10, proven_float_log10)

static pinax_err mtm_fmod(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    args->ri[0] = mtm_bits(proven_float_fmod(mtm_of(args->i[0]), mtm_of(args->i[1])));
    return PINAX_OK;
}
// (x float gives whole float, part float): both with the sign of x; an infinity's part is a zero.
static pinax_err mtm_modf(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    const int64_t  x = args->i[0], sign = x & INT64_MIN;
    const uint64_t mag = (uint64_t)x & ~(UINT64_C(1) << 63);
    if (mag > UINT64_C(0x7ff0000000000000)) {
        args->ri[0] = args->ri[1] = INT64_C(0x7ff8000000000000);
        return PINAX_OK;
    }
    if (mag == UINT64_C(0x7ff0000000000000)) {
        args->ri[0] = x;
        args->ri[1] = sign;
        return PINAX_OK;
    }
    const double  whole = proven_float_trunc(mtm_of(x));
    const int64_t part = mtm_bits(mtm_of(x) - whole);
    args->ri[0] = mtm_bits(whole);
    args->ri[1] = (part & INT64_MAX) ? part : sign;
    return PINAX_OK;
}
static pinax_err mtm_pi(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    args->ri[0] = INT64_C(0x400921fb54442d18);
    return PINAX_OK;
}

pinax_err pinax_host_register_math_more(pinax_state *state) {
    static const pinax_word_def words[] = {
        {"asin", "(x float gives r float)", mtm_asin, NULL, PINAX_WORD_PURE},
        {"acos", "(x float gives r float)", mtm_acos, NULL, PINAX_WORD_PURE},
        {"atan", "(x float gives r float)", mtm_atan, NULL, PINAX_WORD_PURE},
        {"log2", "(x float gives r float)", mtm_log2, NULL, PINAX_WORD_PURE},
        {"log10", "(x float gives r float)", mtm_log10, NULL, PINAX_WORD_PURE},
        {"fmod", "(x float, y float gives r float)", mtm_fmod, NULL, PINAX_WORD_PURE},
        {"modf", "(x float gives whole float, part float)", mtm_modf, NULL, PINAX_WORD_PURE},
        {"pi", "(gives r float)", mtm_pi, NULL, PINAX_WORD_PURE},
    };
    return pinax_register(state, "math", words, sizeof words / sizeof words[0]);
}
