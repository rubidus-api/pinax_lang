/*
 * pinax_host.h - the standard host modules of Pinax (RFC-0009 section 5, RFC-0015).
 *
 * Ordinary host words written against pinax.h alone. A host links this file's library only
 * when it wants them, registers the modules it chooses, and may replace any of them with its
 * own. Unlike the core they use the operating system.
 *
 *   io      print println eprint eprintln (s str)  read_line read_all (gives s str or fail)  flush ()
 *           read (buf buffer gives n int or fail): what one read gives; 0 at the end
 *   file    open_read open_write (path str gives owned file or fail)
 *           write (s str, f file or fail)          read_line (f file gives line str or fail)
 *           read_all (path str gives body str or fail)        close (f owned file)
 *           read (f file, buf buffer gives n int or fail): appends to the buffer; 0 at the end
 *           open_append open_edit (path str gives owned file or fail)   open_temp (gives owned file or fail)
 *           seek (at int, f file or fail)  pos size (f file gives n int or fail)  truncate (n int, f file or fail)
 *           sync (f file or fail)
 *   The words that make a str in the region have buffer forms that append to a buffer instead:
 *   io.read_line_into (buf buffer or fail), file.read_line_into (f file, buf buffer or fail),
 *   file.read_all_into (path str, buf buffer or fail). At the end of the input they fail with
 *   not_found, and with full when the buffer has no room for the line or the file.
 *   clock   now_ms monotonic_ns cpu_ns (gives int)        sleep (ms int)
 *   random  random (gives int)   random_below (n int gives int)   seed (n int)
 *   sqlite  (RFC-0043) see pinax_host_register_sqlite below
 *   math    exp log pow sin cos tan atan2, see pinax_host_register_math below; asin acos atan log2 log10 fmod modf
 *           pi, see pinax_host_register_math_more
 *   date utf8 rng txt fs (RFC-0060): see pinax_host_register_date and the functions after it
 *   env     arg_count (gives int)   arg (i int gives s str or fail)   getenv (name str gives s str or fail)
 *           os_name (gives s str)
 */
#ifndef PINAX_HOST_H
#define PINAX_HOST_H

#include "pinax.h"
#if !defined(__cplusplus) && (!defined(__STDC_VERSION__) || __STDC_VERSION__ < 202311L)
#include <stdbool.h> /* bool is a keyword from C23 on */
#endif

/* The host library's own export macro: it stays a static library when the core is shared (RFC-0058 B6). */
#ifndef PINAX_HOST_API
#define PINAX_HOST_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Registers one module by name ("io", "file", "clock", "random", "env", "sh"), before code is
 * loaded. PINAX_ERR_NOT_FOUND for another name. "sh" runs commands through the system shell
 * (RFC-0040 part B): register it only for scripts that may; its pipes are files of "file". */
PINAX_HOST_API pinax_err pinax_host_register(pinax_state *state, const char *module);
/* Registers the first five (not "sh"), and pinax_host_barrier as the state's barrier. */
PINAX_HOST_API pinax_err pinax_host_register_all(pinax_state *state);
/* The module "sqlite" (RFC-0043): SQLite as words, in a part of this library of its own. It is
 * not registered by pinax_host_register_all, and there is no name for it in pinax_host_register:
 * a host that never calls this function does not link SQLite. A script that may use it may read and
 * write any database file the process can open (also by ATTACH): register it as you would "file".
 * (pnx built with PNX_SQLITE=0 has no sqlite: ./nob reads that variable.) */
PINAX_HOST_API pinax_err pinax_host_register_sqlite(pinax_state *state);
/* The module "math" (D0121): exp log sin cos tan (x float gives r float), pow (x float, y float gives r float),
 * atan2 (y float, x float gives r float), each correctly rounded, the same bits on every build. It is in an archive
 * of its own, which a host links or leaves out: libpinax_math.a (fast: some hundreds of KiB) or libpinax_math_small.a
 * (the same results, some KiB, about a hundred times slower), and pinax_math.c beside pinax.c (the small one). Not
 * registered by pinax_host_register_all. f.sqrt f.floor f.ceil f.trunc f.round f.min f.max are in the core. */
PINAX_HOST_API pinax_err pinax_host_register_math(pinax_state *state);
/* Eight more of "math": asin acos atan log2 log10 (x float gives r float), fmod (x float, y float gives r float), modf
 * (x float gives whole float, part float), pi (gives r float). In the same archives, as a member of its own: a host
 * that calls only pinax_host_register_math links none of it. */
PINAX_HOST_API pinax_err pinax_host_register_math_more(pinax_state *state);
/* Modules of pure procedures (RFC-0060): the calendar (years 1 to 9999, UTC), characters and their code points, random
 * numbers whose state the program holds, and forms of text. In libpinax_more.a and pinax_more.c, each a member of its
 * own or registered alone; not registered by pinax_host_register_all. */
PINAX_HOST_API pinax_err pinax_host_register_date(pinax_state *state);
PINAX_HOST_API pinax_err pinax_host_register_utf8(pinax_state *state);
PINAX_HOST_API pinax_err pinax_host_register_rng(pinax_state *state);
PINAX_HOST_API pinax_err pinax_host_register_txt(pinax_state *state);
/* The module `calls` (RFC-0061): calls.failure, the places the last failure passed, and calls.now, the calls that led
 * here, as text. A script that is not to see the names of the program around it does not get it. */
PINAX_HOST_API pinax_err pinax_host_register_calls(pinax_state *state);
/* The module "fs": files and directories by path (removed, renamed, copied, made, listed), in libpinax_more.a. It
 * reaches whatever the process may: no directory bounds it. Register it only for scripts that may. */
PINAX_HOST_API pinax_err pinax_host_register_fs(pinax_state *state);
/* Process-wide memory limits of SQLite in bytes: a soft one (caches shrink) and a hard one (an
 * allocation past it fails as err.full). 0 is no limit; a negative value leaves it as it is.
 * Defaults 64 MiB and 256 MiB. May be called before or after registering. */
PINAX_HOST_API void pinax_host_sqlite_limits(int64_t soft_bytes, int64_t hard_bytes);
/* What a dot that ends a statement finishes for these modules (pinax_on_barrier): the output
 * they hold back is written. `user` is not used. */
PINAX_HOST_API void pinax_host_barrier(void *user);
/* After a run or a load that sh.exit stopped (it answers PINAX_ERR_INTERRUPTED): true, and the
 * status asked for (0 to 255). It tells it once, and of the calling thread: asked again, or after
 * an interruption of another cause, it is false. */
PINAX_HOST_API bool pinax_host_exit_asked(int *status);
/* What env.arg_count and env.arg report. The strings must outlive the states that read them. */
PINAX_HOST_API void pinax_host_set_args(int count, const char *const *args);

/* A file mapped read-only and shared with every process that maps it, for pinax_share_file().
 * The bytes start at a page. Unmap it after the states that read it are closed. An empty file is
 * PINAX_ERR_FORMAT; a file that cannot be opened is PINAX_ERR_NOT_FOUND, or PINAX_ERR_FAILED for
 * another reason. */
typedef struct pinax_mapping pinax_mapping;
PINAX_HOST_API pinax_err pinax_map_file(const char *path, pinax_str *bytes, pinax_mapping **out);
PINAX_HOST_API void      pinax_unmap_file(pinax_mapping *mapping);

#ifdef __cplusplus
}
#endif

#endif /* PINAX_HOST_H */
