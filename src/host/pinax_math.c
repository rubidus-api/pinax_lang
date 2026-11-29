// pinax_math.c - the host module math (RFC-0056 phase 3, D0119, D0121): exp, log, pow, sin, cos, tan and atan2 of
// float, each correctly rounded on proven_math, the same bits whichever archive holds it. It is a module of its own,
// in two archives of the same function: libpinax_math.a (proven_math's fast path, CORE-MATH) and
// libpinax_math_small.a (its integer path, some KiB, slower). A host that registers it links one; a host that does
// not carries none of it, and `use math .` is refused at load. A float comes as the 64 bits of a double in an int
// slot (D0112); a NaN result is the one quiet NaN, as the core's.
#include "pinax_host.h"
#include "proven/float_math.h"

#define MTH_QNAN INT64_C(0x7ff8000000000000)

static double mth_of(int64_t bits) {
    double d;
    __builtin_memcpy(&d, &bits, 8);
    return d;
}

static int64_t mth_bits(double d) {
    int64_t bits;
    __builtin_memcpy(&bits, &d, 8);
    return ((uint64_t)bits & ~(UINT64_C(1) << 63)) > UINT64_C(0x7ff0000000000000) ? MTH_QNAN : bits;
}

#define MTH_ONE(name, fn)                                                                          \
    static pinax_err name(pinax_call *call, void *user, const pinax_args *args) {                  \
        (void)call, (void)user;                                                                    \
        args->ri[0] = mth_bits(fn(mth_of(args->i[0])));                                            \
        return PINAX_OK;                                                                           \
    }
MTH_ONE(mth_exp, proven_float_exp)
MTH_ONE(mth_log, proven_float_log)
MTH_ONE(mth_sin, proven_float_sin)
MTH_ONE(mth_cos, proven_float_cos)
MTH_ONE(mth_tan, proven_float_tan)

static pinax_err mth_pow(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    args->ri[0] = mth_bits(proven_float_pow(mth_of(args->i[0]), mth_of(args->i[1])));
    return PINAX_OK;
}

static pinax_err mth_atan2(pinax_call *call, void *user, const pinax_args *args) { // y x math.atan2 is atan2(y, x)
    (void)call, (void)user;
    args->ri[0] = mth_bits(proven_float_atan2(mth_of(args->i[0]), mth_of(args->i[1])));
    return PINAX_OK;
}

pinax_err pinax_host_register_math(pinax_state *state) {
    static const pinax_word_def words[] = {
        {"exp", "(x float gives r float)", mth_exp, NULL, PINAX_WORD_PURE},
        {"log", "(x float gives r float)", mth_log, NULL, PINAX_WORD_PURE},
        {"pow", "(x float, y float gives r float)", mth_pow, NULL, PINAX_WORD_PURE},
        {"sin", "(x float gives r float)", mth_sin, NULL, PINAX_WORD_PURE},
        {"cos", "(x float gives r float)", mth_cos, NULL, PINAX_WORD_PURE},
        {"tan", "(x float gives r float)", mth_tan, NULL, PINAX_WORD_PURE},
        {"atan2", "(y float, x float gives r float)", mth_atan2, NULL, PINAX_WORD_PURE},
    };
    return pinax_register(state, "math", words, sizeof words / sizeof words[0]);
}
