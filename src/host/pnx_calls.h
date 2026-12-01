// pnx_calls.h - one frame of pinax_trace_frame() as a line of text (RFC-0061): of the module `calls`, of pnx and of the
// playground. Not part of the interface.
#ifndef PNX_CALLS_H
#define PNX_CALLS_H
#include "pinax.h"

[[maybe_unused]] static size_t pnx_calls_put(char *out, size_t cap, size_t n, const char *text, size_t len) {
    for (size_t k = 0; k < len && n < cap; ++k)
        out[n++] = text[k];
    return n;
}
[[maybe_unused]] static size_t pnx_calls_num(char *out, size_t cap, size_t n, uint32_t v) {
    char   d[10];
    size_t k = sizeof d;
    do
        d[--k] = (char)('0' + v % 10);
    while (v /= 10);
    return pnx_calls_put(out, cap, n, d + k, sizeof d - k);
}
// "lib:3: inner", "lib: inner" without a line; `file` when it is not empty stands for the module.
[[maybe_unused]] static size_t pnx_calls_line(char *out, size_t cap, const pinax_frame *f, pinax_str file) {
    size_t n = 0;
    if (f->kind == PINAX_FRAME_SKIPPED) {
        n = pnx_calls_put(out, cap, n, "... ", 4);
        n = pnx_calls_num(out, cap, n, f->skipped);
        return pnx_calls_put(out, cap, n, " more", 5);
    }
    const pinax_str m = file.len ? file : f->module;
    n = pnx_calls_put(out, cap, n, (const char *)m.ptr, m.len);
    if (f->line) {
        n = m.len ? pnx_calls_put(out, cap, n, ":", 1) : pnx_calls_put(out, cap, n, "line ", 5);
        n = pnx_calls_num(out, cap, n, f->line);
    }
    if (f->word.len) {
        if (n)
            n = pnx_calls_put(out, cap, n, ": ", 2);
        n = pnx_calls_put(out, cap, n, (const char *)f->word.ptr, f->word.len);
    }
    if (f->kind == PINAX_FRAME_TAIL)
        n = pnx_calls_put(out, cap, n, " (and calls in its last place)", 30);
    else if (f->kind == PINAX_FRAME_TASK)
        n = pnx_calls_put(out, cap, n, " (resumed the task)", 19);
    return n ? n : pnx_calls_put(out, cap, n, "?", 1);
}
// What pnx and the playground show below the locals of a fault: frame `k` of part 0, the places of the failure that ended
// the run (its last place is the fault's; none when it passed only one), and of part 1, the calls around the fault.
[[maybe_unused]] static bool pnx_calls_shown(const pinax_state *st, unsigned part, uint32_t k, pinax_frame *f) {
    *f = (pinax_frame){.struct_size = sizeof *f};
    if (part == 1)
        return pinax_trace_frame(st, PINAX_TRACE_FAULT, k + 1, f) == PINAX_OK;
    pinax_frame fault = {.struct_size = sizeof fault};
    uint32_t    n = 0;
    while (pinax_trace_frame(st, PINAX_TRACE_FAILURE, n, f) == PINAX_OK)
        ++n;
    if (n < 2 || pinax_trace_frame(st, PINAX_TRACE_FAULT, 0, &fault) != PINAX_OK || f->line != fault.line || f->word.len != fault.word.len)
        return false;
    for (size_t at = 0; at < fault.word.len; ++at)
        if (f->word.ptr[at] != fault.word.ptr[at])
            return false;
    return pinax_trace_frame(st, PINAX_TRACE_FAILURE, k, f) == PINAX_OK;
}
[[maybe_unused]] static const char *const pnx_calls_titles[2] = {"the failure came from", "called by"};
#endif
