// pinax_left_out.c - what stands for a standard module a build leaves out (D0122). The compiler refuses `use` of
// such a module and the loader refuses its instructions, so none of these is called; each answers as on an input it
// cannot read, so that even a call that slipped through could not run a wrong result.
#include "pinax_internal.h"

#if defined(PINAX_NO_JSON)
int pnx_json_next(const uint8_t *s, uint32_t n, uint32_t *start, uint32_t *len, bool *escaped, uint32_t *past) {
    (void)s, (void)n, (void)start, (void)len, (void)escaped, (void)past;
    return -1;
}
int pnx_json_skip(const uint8_t *s, uint32_t n, uint32_t *past) { (void)s, (void)n, (void)past; return -1; }
uint32_t pnx_json_unescape(const uint8_t *in, uint32_t n, uint8_t *out) { (void)in, (void)n, (void)out; return 0; }
uint32_t pnx_json_quote(const uint8_t *in, uint32_t n, uint8_t *out, uint64_t cap) {
    (void)in, (void)n, (void)out, (void)cap;
    return PNX_TXT_FULL;
}
bool pnx_json_valid(const uint8_t *s, uint32_t n) { (void)s, (void)n; return false; }
int pnx_json_at(const uint8_t *s, uint32_t n, const uint8_t *path, uint32_t pn, int *kind, uint32_t *start, uint32_t *len, bool *escaped) {
    (void)s, (void)n, (void)path, (void)pn, (void)kind, (void)start, (void)len, (void)escaped;
    return -1;
}
uint32_t pnx_json_minify(const uint8_t *s, uint32_t n, uint8_t *out, uint64_t cap) {
    (void)s, (void)n, (void)out, (void)cap;
    return PNX_TXT_BAD;
}
uint32_t pnx_json_pretty(const uint8_t *s, uint32_t n, uint32_t indent, uint8_t *out, uint64_t cap) {
    (void)s, (void)n, (void)indent, (void)out, (void)cap;
    return PNX_TXT_BAD;
}
#endif

#if defined(PINAX_NO_CSV)
int pnx_csv_field(const uint8_t *s, uint32_t n, uint32_t *start, uint32_t *len, bool *doubled, uint32_t *past, bool *last) {
    (void)s, (void)n, (void)start, (void)len, (void)doubled, (void)past, (void)last;
    return -1;
}
uint32_t pnx_csv_quote(const uint8_t *in, uint32_t n, uint8_t *out, uint64_t cap) {
    (void)in, (void)n, (void)out, (void)cap;
    return PNX_TXT_FULL;
}
#endif

#if defined(PINAX_NO_TOML)
int pnx_toml_next(const uint8_t *s, uint32_t n, int *kind, uint32_t *key_off, uint32_t *key_len, uint32_t *val_off,
                  uint32_t *val_len, uint32_t *past) {
    (void)s, (void)n, (void)kind, (void)key_off, (void)key_len, (void)val_off, (void)val_len, (void)past;
    return -1;
}
bool pnx_toml_valid(const uint8_t *s, uint32_t n) { (void)s, (void)n; return false; }
size_t pnx_toml_check_room(uint32_t n) { (void)n; return 0; }
int pnx_toml_check(const uint8_t *s, uint32_t n, uint8_t *mem, size_t memlen) { (void)s, (void)n, (void)mem, (void)memlen; return -1; }
size_t pnx_toml_write_room(uint32_t n, uint32_t extra) { (void)n, (void)extra; return 0; }
int pnx_toml_string(const uint8_t *s, uint32_t n, uint32_t *off, uint32_t *len) { (void)s, (void)n, (void)off, (void)len; return -1; }
uint32_t pnx_toml_decode(const uint8_t *in, uint32_t n, uint8_t *out) { (void)in, (void)n, (void)out; return 0; }
int pnx_toml_set(const uint8_t *s, uint32_t n, const uint8_t *path, uint32_t pn, int kind, const uint8_t *val, uint32_t vn,
                 uint8_t *out, uint64_t cap, uint32_t *outlen, uint8_t *mem, size_t memlen) {
    (void)s, (void)n, (void)path, (void)pn, (void)kind, (void)val, (void)vn, (void)out, (void)cap, (void)outlen, (void)mem,
        (void)memlen;
    return -1;
}
int pnx_toml_remove(const uint8_t *s, uint32_t n, const uint8_t *path, uint32_t pn, uint8_t *out, uint64_t cap, uint32_t *outlen,
                    uint8_t *mem, size_t memlen) {
    (void)s, (void)n, (void)path, (void)pn, (void)out, (void)cap, (void)outlen, (void)mem, (void)memlen;
    return -1;
}
int pnx_toml_at(const uint8_t *s, uint32_t n, const uint8_t *path, uint32_t pn, int *kind, uint32_t *off, uint32_t *len) {
    (void)s, (void)n, (void)path, (void)pn, (void)kind, (void)off, (void)len;
    return -1;
}
#endif

#if defined(PINAX_NO_MD)
int pnx_md_next(const uint8_t *s, uint32_t n, int *kind, int *level, uint32_t *off, uint32_t *len, uint32_t *past) {
    (void)s, (void)n, (void)kind, (void)level, (void)off, (void)len, (void)past;
    return -1;
}
uint32_t pnx_md_html(const uint8_t *s, uint32_t n, uint8_t *out, uint64_t cap) { (void)s, (void)n, (void)out, (void)cap; return PNX_TXT_BAD; }
uint32_t pnx_md_inline(const uint8_t *s, uint32_t n, uint8_t *out, uint64_t cap) { (void)s, (void)n, (void)out, (void)cap; return PNX_TXT_BAD; }
#endif

#if defined(PINAX_NO_REX)
uint32_t pnx_rex_compile(const uint8_t *pat, uint32_t plen, uint8_t *out, uint32_t cap, const char **why, uint32_t *at) {
    (void)pat, (void)plen, (void)out, (void)cap, (void)at;
    *why = "rex is not in this build of the library";
    return 0;
}
uint32_t pnx_rex_groups(const uint8_t *prog, uint32_t len) { (void)prog, (void)len; return 0; }
size_t pnx_rex_work(const uint8_t *prog, uint32_t len) { (void)prog, (void)len; return 0; }
int pnx_rex_search(const uint8_t *prog, uint32_t plen, const uint8_t *s, uint32_t len, uint32_t from, uint32_t *found,
                   void *work, uint64_t *steps) {
    (void)prog, (void)plen, (void)s, (void)len, (void)from, (void)found, (void)work, (void)steps;
    return -1;
}
#endif

#if !defined(PINAX_NO_JSON) && !defined(PINAX_NO_CSV) && !defined(PINAX_NO_TOML) && !defined(PINAX_NO_MD) && !defined(PINAX_NO_REX)
typedef int pnx_nothing_left_out; // an empty file is not ISO C
#endif
