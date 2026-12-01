// pinax_more.c - the host modules date, utf8, rng and txt (RFC-0060): pure procedures, the same answers on every
// build, no operating system and no C library (the WebAssembly build has them too). Written against pinax.h. Each is
// registered by a function of its own, and a host that does not call it links none of it.
#include "pinax_host.h"
#include "pnx_calls.h"

#include "proven/float_format.h"
#include "proven/utf.h"

#include <stdint.h>

static pinax_err text_out(pinax_call *call, const pinax_args *args, const char *bytes, size_t n) {
    static const unsigned char none[1] = {0};
    if (!n) {
        args->rs[0] = (pinax_str){none, 0};
        return PINAX_OK;
    }
    const pinax_mem room = pinax_call_alloc(call, n);
    if (!room.ptr)
        return PINAX_ERR_FULL;
    for (size_t k = 0; k < n; ++k)
        ((unsigned char *)room.ptr)[k] = (unsigned char)bytes[k];
    args->rs[0] = (pinax_str){room.ptr, n};
    return PINAX_OK;
}

// ---- date ---------------------------------------------------------------------------------
// A time is milliseconds from 1970-01-01 UTC, as clock.now_ms gives. Years 1 to 9999 of the Gregorian calendar, carried
// back before its time (proleptic). proven's calendar counts 64-bit nanoseconds (1677 to 2262), so the arithmetic is here.

#define DAY_MS   INT64_C(86400000)
#define DATE_MIN INT64_C(-62135596800000) // 0001-01-01T00:00:00.000Z
#define DATE_MAX INT64_C(253402300799999) // 9999-12-31T23:59:59.999Z

static bool date_ok(int64_t ms) {
    return ms >= DATE_MIN && ms <= DATE_MAX;
}
static bool leap(int64_t y) {
    return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
}
static int64_t month_days(int64_t y, int64_t m) {
    static const unsigned char days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return days[m - 1] + (m == 2 && leap(y));
}
// Days from 1970-01-01 to y-m-d: years counted from March, so that the leap day ends a year.
static int64_t days_of(int64_t y, int64_t m, int64_t d) {
    y -= m <= 2;
    const int64_t era = y / 400, yoe = y - era * 400; // y is 0 or more here
    const int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static int64_t day_number(int64_t ms) { // rounded down
    return ms >= 0 ? ms / DAY_MS : -((-ms - 1) / DAY_MS) - 1;
}
static void civil_of(int64_t days, int64_t *y, int64_t *m, int64_t *d) {
    const int64_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = yoe + era * 400 + (*m <= 2);
}
static bool date_valid(int64_t y, int64_t m, int64_t d) {
    return y >= 1 && y <= 9999 && m >= 1 && m <= 12 && d >= 1 && d <= month_days(y, m);
}

static pinax_err date_civil(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    if (!date_ok(args->i[0]))
        return PINAX_ERR_RANGE;
    int64_t y, m, d;
    civil_of(day_number(args->i[0]), &y, &m, &d);
    args->ri[0] = y;
    args->ri[1] = m;
    args->ri[2] = d;
    return PINAX_OK;
}
static pinax_err date_time(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    if (!date_ok(args->i[0]))
        return PINAX_ERR_RANGE;
    const int64_t in = args->i[0] - day_number(args->i[0]) * DAY_MS;
    args->ri[0] = in / 3600000;
    args->ri[1] = in / 60000 % 60;
    args->ri[2] = in / 1000 % 60;
    args->ri[3] = in % 1000;
    return PINAX_OK;
}
static pinax_err date_weekday(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    if (!date_ok(args->i[0]))
        return PINAX_ERR_RANGE;
    args->ri[0] = (day_number(args->i[0]) + 719163) % 7; // 0001-01-01 is day -719162, a Monday; 0 is Sunday
    return PINAX_OK;
}
static pinax_err date_year_day(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    if (!date_ok(args->i[0]))
        return PINAX_ERR_RANGE;
    int64_t       y, m, d;
    const int64_t day = day_number(args->i[0]);
    civil_of(day, &y, &m, &d);
    args->ri[0] = day - days_of(y, 1, 1) + 1;
    return PINAX_OK;
}
static pinax_err date_from(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    const int64_t *a = args->i;
    if (!date_valid(a[0], a[1], a[2]) || a[3] < 0 || a[3] > 23 || a[4] < 0 || a[4] > 59 || a[5] < 0 || a[5] > 59)
        return PINAX_ERR_RANGE;
    args->ri[0] = days_of(a[0], a[1], a[2]) * DAY_MS + (a[3] * 3600 + a[4] * 60 + a[5]) * 1000;
    return PINAX_OK;
}
static pinax_err date_add_days(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    const int64_t ms = args->i[0], n = args->i[1];
    if (!date_ok(ms) || n > 3652058 || n < -3652058 || !date_ok(ms + n * DAY_MS))
        return PINAX_ERR_RANGE;
    args->ri[0] = ms + n * DAY_MS;
    return PINAX_OK;
}
static pinax_err date_add_months(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    const int64_t ms = args->i[0], n = args->i[1];
    if (!date_ok(ms) || n > 119987 || n < -119987)
        return PINAX_ERR_RANGE;
    int64_t       y, m, d;
    const int64_t day = day_number(ms);
    civil_of(day, &y, &m, &d);
    const int64_t months = y * 12 + (m - 1) + n; // from year 0
    if (months < 12 || months >= 120000)
        return PINAX_ERR_RANGE;
    y = months / 12;
    m = months % 12 + 1;
    if (d > month_days(y, m))
        d = month_days(y, m);
    args->ri[0] = days_of(y, m, d) * DAY_MS + (ms - day * DAY_MS);
    return PINAX_OK;
}
static void put_digits(char *at, int64_t n, int width) {
    for (int k = width; k-- > 0; n /= 10)
        at[k] = (char)('0' + n % 10);
}
// (ms int, offset_min int gives s str or fail): 2026-12-01T09:30:00.000+09:00, "Z" for no offset.
static pinax_err date_rfc3339(pinax_call *call, void *user, const pinax_args *args) {
    (void)user;
    const int64_t ms = args->i[0], offset = args->i[1];
    if (!date_ok(ms) || offset < -1439 || offset > 1439 || !date_ok(ms + offset * 60000))
        return PINAX_ERR_RANGE;
    const int64_t local = ms + offset * 60000, day = day_number(local), in = local - day * DAY_MS;
    int64_t       y, m, d;
    civil_of(day, &y, &m, &d);
    char s[29] = "0000-00-00T00:00:00.000+00:00";
    put_digits(s, y, 4);
    put_digits(s + 5, m, 2);
    put_digits(s + 8, d, 2);
    put_digits(s + 11, in / 3600000, 2);
    put_digits(s + 14, in / 60000 % 60, 2);
    put_digits(s + 17, in / 1000 % 60, 2);
    put_digits(s + 20, in % 1000, 3);
    if (!offset) {
        s[23] = 'Z';
        return text_out(call, args, s, 24);
    }
    const int64_t off = offset < 0 ? -offset : offset;
    s[23] = offset < 0 ? '-' : '+';
    put_digits(s + 24, off / 60, 2);
    put_digits(s + 27, off % 60, 2);
    return text_out(call, args, s, 29);
}
static bool digits_at(pinax_str s, size_t at, int n, int64_t *out) {
    if (at > s.len || s.len - at < (size_t)n)
        return false;
    *out = 0;
    for (int k = 0; k < n; ++k) {
        const unsigned char c = s.ptr[at + (size_t)k];
        if (c < '0' || c > '9')
            return false;
        *out = *out * 10 + (c - '0');
    }
    return true;
}
// (s str gives ms int, offset_min int or fail): the whole text is one RFC 3339 time ("T", "t" or a space between; any
// number of digits of a second, cut to milliseconds; a leap second at 23:59:60 UTC is the second after it).
static pinax_err date_parse(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    const pinax_str s = args->s[0];
    int64_t         y, m, d, h, mi, sec, milli = 0, oh, om;
    if (s.len < 20 || !digits_at(s, 0, 4, &y) || s.ptr[4] != '-' || !digits_at(s, 5, 2, &m) || s.ptr[7] != '-' ||
        !digits_at(s, 8, 2, &d) || (s.ptr[10] != 'T' && s.ptr[10] != 't' && s.ptr[10] != ' ') ||
        !digits_at(s, 11, 2, &h) || s.ptr[13] != ':' || !digits_at(s, 14, 2, &mi) || s.ptr[16] != ':' ||
        !digits_at(s, 17, 2, &sec))
        return PINAX_ERR_FORMAT;
    size_t at = 19;
    if (s.ptr[at] == '.') {
        const size_t first = ++at;
        for (int64_t unit = 100; at < s.len && s.ptr[at] >= '0' && s.ptr[at] <= '9'; ++at, unit /= 10)
            milli += (s.ptr[at] - '0') * unit;
        if (at == first)
            return PINAX_ERR_FORMAT;
    }
    if (at >= s.len)
        return PINAX_ERR_FORMAT;
    int64_t offset = 0;
    if (s.ptr[at] == 'Z' || s.ptr[at] == 'z') {
        ++at;
    } else if (s.ptr[at] == '+' || s.ptr[at] == '-') {
        if (!digits_at(s, at + 1, 2, &oh) || s.len - at < 6 || s.ptr[at + 3] != ':' || !digits_at(s, at + 4, 2, &om) ||
            oh > 23 || om > 59)
            return PINAX_ERR_FORMAT;
        offset = oh * 60 + om;
        if (s.ptr[at] == '-')
            offset = -offset;
        at += 6;
    } else {
        return PINAX_ERR_FORMAT;
    }
    if (at != s.len || !date_valid(y, m, d) || h > 23 || mi > 59 || sec > 60)
        return PINAX_ERR_FORMAT;
    int64_t ms = days_of(y, m, d) * DAY_MS + (h * 3600 + mi * 60 + sec) * 1000 - offset * 60000;
    if (sec == 60 && (ms % DAY_MS) != 0) // the second before it is 23:59:59 UTC, or there is no such second
        return PINAX_ERR_FORMAT;
    ms += milli;
    if (!date_ok(ms))
        return PINAX_ERR_RANGE;
    args->ri[0] = ms;
    args->ri[1] = offset;
    return PINAX_OK;
}

pinax_err pinax_host_register_date(pinax_state *state) {
    static const pinax_word_def words[] = {
        {"civil", "(ms int gives y int, m int, d int)", date_civil, NULL, PINAX_WORD_PURE},
        {"time", "(ms int gives h int, mi int, s int, milli int)", date_time, NULL, PINAX_WORD_PURE},
        {"weekday", "(ms int gives n int)", date_weekday, NULL, PINAX_WORD_PURE},
        {"year_day", "(ms int gives n int)", date_year_day, NULL, PINAX_WORD_PURE},
        {"from", "(y int, m int, d int, h int, mi int, s int gives ms int or fail)", date_from, NULL, PINAX_WORD_PURE},
        {"add_days", "(ms int, n int gives ms int or fail)", date_add_days, NULL, PINAX_WORD_PURE},
        {"add_months", "(ms int, n int gives ms int or fail)", date_add_months, NULL, PINAX_WORD_PURE},
        {"rfc3339", "(ms int, offset_min int gives s str or fail)", date_rfc3339, NULL, PINAX_WORD_PURE},
        {"parse", "(s str gives ms int, offset_min int or fail)", date_parse, NULL, PINAX_WORD_PURE},
    };
    return pinax_register(state, "date", words, sizeof words / sizeof words[0]);
}

// ---- utf8 ---------------------------------------------------------------------------------

static proven_u8str_view_t view_of(pinax_str s) {
    return (proven_u8str_view_t){s.ptr, s.len};
}

static pinax_err utf8_encode(pinax_call *call, void *user, const pinax_args *args) {
    (void)user;
    proven_byte_t       out[4];
    const proven_size_t n =
        args->i[0] < 0 || args->i[0] > 0x10ffff ? 0 : proven_utf8_encode_one((proven_u32)args->i[0], out);
    return n ? text_out(call, args, (const char *)out, n) : PINAX_ERR_RANGE;
}
static pinax_err utf8_append(pinax_call *call, void *user, const pinax_args *args) {
    (void)user;
    proven_byte_t       out[4];
    const proven_size_t n =
        args->i[0] < 0 || args->i[0] > 0x10ffff ? 0 : proven_utf8_encode_one((proven_u32)args->i[0], out);
    if (!n)
        return PINAX_ERR_RANGE;
    const pinax_mem room = pinax_call_buffer(call, args->i[1], 0);
    if (room.len < n)
        return PINAX_ERR_FULL;
    for (size_t k = 0; k < n; ++k)
        ((unsigned char *)room.ptr)[k] = out[k];
    (void)pinax_call_buffer(call, args->i[1], n);
    return PINAX_OK;
}
static pinax_err utf8_decode(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    if (!args->s[0].len)
        return PINAX_ERR_NOT_FOUND;
    const proven_utf8_char_t c = proven_utf8_decode_next(view_of(args->s[0]), 0);
    if (c.err != PROVEN_OK)
        return PINAX_ERR_FORMAT;
    args->ri[0] = (int64_t)c.cp;
    args->rs[0] = (pinax_str){args->s[0].ptr + c.len, args->s[0].len - c.len};
    return PINAX_OK;
}
static pinax_err utf8_count(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    const proven_u8str_view_t s = view_of(args->s[0]);
    int64_t                   n = 0;
    for (proven_size_t at = 0; at < s.size; ++n) {
        const proven_utf8_char_t c = proven_utf8_decode_next(s, at);
        if (c.err != PROVEN_OK)
            return PINAX_ERR_FORMAT;
        at += c.len;
    }
    args->ri[0] = n;
    return PINAX_OK;
}
// (s str, n int gives at int or fail): where character n (from 0) begins; the end of the text for n = the count.
static pinax_err utf8_offset(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    const proven_u8str_view_t s = view_of(args->s[0]);
    proven_size_t             at = 0;
    if (args->i[0] < 0)
        return PINAX_ERR_RANGE;
    for (int64_t k = 0; k < args->i[0]; ++k) {
        if (at == s.size)
            return PINAX_ERR_RANGE;
        const proven_utf8_char_t c = proven_utf8_decode_next(s, at);
        if (c.err != PROVEN_OK)
            return PINAX_ERR_FORMAT;
        at += c.len;
    }
    args->ri[0] = (int64_t)at;
    return PINAX_OK;
}
static pinax_err utf8_bad_at(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    const proven_u8str_view_t s = view_of(args->s[0]);
    for (proven_size_t at = 0; at < s.size;) {
        const proven_utf8_char_t c = proven_utf8_decode_next(s, at);
        if (c.err != PROVEN_OK) {
            args->ri[0] = (int64_t)at;
            return PINAX_OK;
        }
        at += c.len;
    }
    return PINAX_ERR_NOT_FOUND;
}

pinax_err pinax_host_register_utf8(pinax_state *state) {
    static const pinax_word_def words[] = {
        {"encode", "(cp int gives s str or fail)", utf8_encode, NULL, PINAX_WORD_PURE},
        {"append", "(cp int, buf buffer or fail)", utf8_append, NULL, 0},
        {"decode", "(s str gives cp int, rest str or fail)", utf8_decode, NULL, PINAX_WORD_PURE},
        {"count", "(s str gives n int or fail)", utf8_count, NULL, PINAX_WORD_PURE},
        {"offset", "(s str, n int gives at int or fail)", utf8_offset, NULL, PINAX_WORD_PURE},
        {"bad_at", "(s str gives at int or fail)", utf8_bad_at, NULL, PINAX_WORD_PURE},
    };
    return pinax_register(state, "utf8", words, sizeof words / sizeof words[0]);
}

// ---- rng ----------------------------------------------------------------------------------
// SplitMix64 (Steele, Lea, Flood; the form of Vigna's splitmix64.c): the state is one int the program holds.

static uint64_t rng_step(uint64_t *state) {
    uint64_t z = (*state += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}
// Below `n` with no bias: a draw past the last whole multiple of n is drawn again. n = 0 stands for 2^64.
static uint64_t rng_under(uint64_t *state, uint64_t n) {
    if (!n)
        return rng_step(state);
    const uint64_t skip = (0 - n) % n; // 2^64 mod n: the draws below it are left out
    for (;;) {
        const uint64_t x = rng_step(state);
        if (x >= skip)
            return x % n;
    }
}
static pinax_err rng_next(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    uint64_t state = (uint64_t)args->i[0];
    args->ri[0] = (int64_t)rng_step(&state);
    args->ri[1] = (int64_t)state;
    return PINAX_OK;
}
static pinax_err rng_below(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    uint64_t state = (uint64_t)args->i[0];
    if (args->i[1] <= 0)
        return PINAX_ERR_RANGE;
    args->ri[0] = (int64_t)rng_under(&state, (uint64_t)args->i[1]);
    args->ri[1] = (int64_t)state;
    return PINAX_OK;
}
static pinax_err rng_between(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    uint64_t      state = (uint64_t)args->i[0];
    const int64_t lo = args->i[1], hi = args->i[2];
    if (lo > hi)
        return PINAX_ERR_RANGE;
    const uint64_t span = (uint64_t)hi - (uint64_t)lo + 1; // 0: every int
    args->ri[0] = (int64_t)((uint64_t)lo + rng_under(&state, span));
    args->ri[1] = (int64_t)state;
    return PINAX_OK;
}
static pinax_err rng_unit(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    uint64_t     state = (uint64_t)args->i[0];
    const double x = (double)(rng_step(&state) >> 11) * 0x1p-53;
    __builtin_memcpy(&args->ri[0], &x, 8);
    args->ri[1] = (int64_t)state;
    return PINAX_OK;
}

pinax_err pinax_host_register_rng(pinax_state *state) {
    static const pinax_word_def words[] = {
        {"next", "(state int gives n int, state int)", rng_next, NULL, PINAX_WORD_PURE},
        {"below", "(state int, n int gives r int, state int)", rng_below, NULL, PINAX_WORD_PURE},
        {"between", "(state int, lo int, hi int gives r int, state int)", rng_between, NULL, PINAX_WORD_PURE},
        {"unit", "(state int gives x float, state int)", rng_unit, NULL, PINAX_WORD_PURE},
    };
    return pinax_register(state, "rng", words, sizeof words / sizeof words[0]);
}

// ---- txt ----------------------------------------------------------------------------------

static pinax_err txt_from_byte(pinax_call *call, void *user, const pinax_args *args) {
    (void)user;
    if (args->i[0] < 0 || args->i[0] > 255)
        return PINAX_ERR_RANGE;
    const char c = (char)args->i[0];
    return text_out(call, args, &c, 1);
}
static pinax_err txt_reverse(pinax_call *call, void *user, const pinax_args *args) {
    (void)user;
    const pinax_str s = args->s[0];
    if (!s.len)
        return text_out(call, args, "", 0);
    const pinax_mem room = pinax_call_alloc(call, s.len);
    if (!room.ptr)
        return PINAX_ERR_FULL;
    for (size_t k = 0; k < s.len; ++k)
        ((unsigned char *)room.ptr)[k] = s.ptr[s.len - 1 - k];
    args->rs[0] = (pinax_str){room.ptr, s.len};
    return PINAX_OK;
}
static pinax_err txt_oct(pinax_call *call, void *user, const pinax_args *args) {
    (void)user;
    char     out[22];
    size_t   at = sizeof out;
    uint64_t n = (uint64_t)args->i[0]; // a negative number is its 64 bits, as fmt.hex
    do
        out[--at] = (char)('0' + (n & 7));
    while (n >>= 3);
    return text_out(call, args, out + at, sizeof out - at);
}
static pinax_err txt_float(pinax_call *call, const pinax_args *args, proven_float_format_mode_t mode) {
    double x;
    __builtin_memcpy(&x, &args->i[0], 8);
    const int64_t digits = args->i[1];
    if (digits < 0 || digits > 18)
        return PINAX_ERR_RANGE;
    const uint64_t mag = (uint64_t)args->i[0] & ~(UINT64_C(1) << 63);
    if (mag > UINT64_C(0x7ff0000000000000))
        return text_out(call, args, "nan", 3);
    if (mag == UINT64_C(0x7ff0000000000000))
        return args->i[0] < 0 ? text_out(call, args, "-inf", 4) : text_out(call, args, "inf", 3);
    char                                out[340]; // a sign, 309 digits, a point and 18
    proven_size_t                       n = 0;
    const proven_float_format_options_t opt = {.mode = mode, .precision = (proven_i32)digits, .never_scientific = true};
    if (proven_float_format_f64_policy(out, sizeof out, x, PROVEN_FLOAT_FORMAT_POLICY_RYU, opt, &n) != PROVEN_OK)
        return PINAX_ERR_FAILED;
    for (proven_size_t k = 0; k < n; ++k) { // the exponent without its plus and leading zeros (7.7 (8)): 1.5e6, 1.5e-7
        if (out[k] != 'e')
            continue;
        proven_size_t from = k + 1, to = k + 1;
        if (out[from] == '-')
            ++from, ++to;
        else if (out[from] == '+')
            ++from;
        while (from + 1 < n && out[from] == '0')
            ++from;
        while (from < n)
            out[to++] = out[from++];
        n = to;
        break;
    }
    return text_out(call, args, out, n);
}
static pinax_err txt_sci(pinax_call *call, void *user, const pinax_args *args) {
    (void)user;
    return txt_float(call, args, PROVEN_FLOAT_FORMAT_MODE_SCIENTIFIC);
}
static pinax_err txt_fixed(pinax_call *call, void *user, const pinax_args *args) {
    (void)user;
    return txt_float(call, args, PROVEN_FLOAT_FORMAT_MODE_FIXED);
}

pinax_err pinax_host_register_txt(pinax_state *state) {
    static const pinax_word_def words[] = {
        {"from_byte", "(n int gives s str)", txt_from_byte, NULL, PINAX_WORD_PURE},
        {"reverse", "(s str gives r str)", txt_reverse, NULL, PINAX_WORD_PURE},
        {"oct", "(n int gives s str)", txt_oct, NULL, PINAX_WORD_PURE},
        {"sci", "(x float, digits int gives s str)", txt_sci, NULL, PINAX_WORD_PURE},
        {"fixed", "(x float, digits int gives s str)", txt_fixed, NULL, PINAX_WORD_PURE},
    };
    return pinax_register(state, "txt", words, sizeof words / sizeof words[0]);
}

// ---- calls (RFC-0061) ---------------------------------------------------------------------

static pinax_err calls_text(pinax_call *call, const pinax_args *args, uint32_t which) {
    pinax_state *const st = pinax_call_state(call);
    char               out[4096]; // a line a frame; what does not fit is left out, whole lines only
    size_t             n = 0;
    pinax_frame        f = {.struct_size = sizeof f};
    for (uint32_t k = 0; pinax_trace_frame(st, which, k, &f) == PINAX_OK; ++k) {
        char         line[200];
        const size_t len = pnx_calls_line(line, sizeof line, &f, (pinax_str){(const unsigned char *)"", 0});
        if (n + len + 1 > sizeof out)
            break;
        if (n)
            out[n++] = '\n';
        n = pnx_calls_put(out, sizeof out, n, line, len);
    }
    return text_out(call, args, out, n);
}
static pinax_err calls_failure(pinax_call *call, void *user, const pinax_args *args) {
    (void)user;
    return calls_text(call, args, PINAX_TRACE_FAILURE);
}
static pinax_err calls_now(pinax_call *call, void *user, const pinax_args *args) {
    (void)user;
    return calls_text(call, args, PINAX_TRACE_NOW);
}

pinax_err pinax_host_register_calls(pinax_state *state) {
    static const pinax_word_def words[] = {
        {"failure", "(gives s str)", calls_failure, NULL, 0},
        {"now", "(gives s str)", calls_now, NULL, 0},
    };
    return pinax_register(state, "calls", words, sizeof words / sizeof words[0]);
}
