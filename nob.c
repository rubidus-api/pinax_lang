// nob.c - Pinax build driver. Self-contained: the C standard library and mkdir only.
//
//   cc -std=c23 -o nob nob.c
//   ./nob                     build build/<target>/libpinax.a (today: the vendored proven_c_lib
//                             parts Pinax uses; the interpreter is not written yet)
//   ./nob test                build, then run the tests (the tests are skipped when tests/ is absent)
//   ./nob check               the public header compiles as C99, C23 and C++17; public files
//                             are ASCII, inside the public list and free of local paths
//   ./nob freestanding        compile the portable part with -ffreestanding
//   ./nob wasm                build/wasm/pinax.wasm and pinax.mjs: the freestanding part and
//                             src/wasm/ for browsers and node ($PINAX_WASM_CC, default clang,
//                             which needs wasm-ld)
//   ./nob all                 check + freestanding + test
//   ./nob clean               remove build/
//   options: --target=win64   cross-compile with MinGW-w64 ($PINAX_WIN64_CC, default
//                             x86_64-w64-mingw32-gcc); --sanitize (ASan + UBSan); --debug;
//            --proofs (PINAX_CHECK_PROOFS: a run-time check the loader proved away stops the
//            program if it fires, RFC-0023; for the tests, the examples and the fuzzer);
//            --switch (PINAX_SWITCH_DISPATCH: the interpreter dispatches with a plain switch, as
//            for a compiler without computed goto)
//
// Two flag sets. Pinax's sources: -std=c23 -Wall -Wextra -pedantic -Werror. The vendored
// proven_c_lib: its own set (no -pedantic, which rejects its __int128), see
// vendor/proven/VENDORED.md.

#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdbool.h>
#include <stdint.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#define make_dir(p) mkdir((p), 0777)
#endif

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// Pinax sources (no OS access; freestanding).
// The numbers of include/pinax.h, for file names (nob includes nothing of the project).
#include "include/pinax.h"
#define PINAX_ABI_OF_HEADER PINAX_ABI
#define PINAX_MINOR_OF_HEADER PINAX_VERSION_MINOR
#define PINAX_PATCH_OF_HEADER PINAX_VERSION_PATCH

static const char *const core_sources[] = {"src/pinax_compile.c", "src/pinax_lex.c", "src/pinax_state.c", "src/pinax_text.c", "src/pinax_vm.c", "src/pinax_ptn.c", "src/pinax_rex.c", "src/pinax_json.c", "src/pinax_toml.c", "src/pinax_md.c", "src/pinax_sheet.c", "src/pinax_sheetio.c", "src/pinax_export.c", "src/pinax_float.c", "src/pinax_left_out.c"};
static const size_t core_count = COUNT(core_sources);

// proven_c_lib files that build without an operating system.
static const char *const proven_portable[] = {
    "src/proven/algorithm.c", "src/proven/arena.c",         "src/proven/array.c",
    "src/proven/buffer.c",    "src/proven/encode.c",
    "src/proven/float_decimal.c", "src/proven/float_format.c", "src/proven/float_parse.c",
    "src/proven/fmt.c",       "src/proven/hash.c",          "src/proven/heap.c",
    "src/proven/map.c",       "src/proven/memory.c",        "src/proven/panic.c",
    "src/proven/pool.c",      "src/proven/random.c",        "src/proven/ring.c",
    "src/proven/scan.c",      "src/proven/time.c",          "src/proven/u8str.c",
    "src/proven/url.c",       "src/proven/utf.c",           "platform/proven_sys_math.c",
    // proven_math's float_ops (sqrt, rounding, fmin/fmax): f.sqrt to f.max of the core (D0121)
    "math/src/float_ops.c",
};
// The host module math (D0121): src/host/pinax_math.c and proven_math's float_math (exp, log, pow, sin, cos, tan,
// atan2), in two archives: libpinax_math.a with CORE-MATH's files (cm/, MIT, vendor/proven/THIRD_PARTY_NOTICES.md;
// the fast path) and libpinax_math_small.a with float_math.c alone, built with PROVEN_FLOAT_MATH_SMALL=1 (the
// integer path, the same bits). The core never calls them.
static const char *const math_module = "src/host/pinax_math.c";
static const char *const math_more_module = "src/host/pinax_math_more.c"; // its extension (RFC-0060)
// The modules date utf8 rng txt, and fs (RFC-0060): libpinax_more.a, and for the pure ones pinax_more.c.
static const char *const more_modules[] = {"src/host/pinax_more.c", "src/host/pinax_fs.c"};
// Every file: float_math.c names all of them. Compiled with a section a function (SECTIONS), so that the
// release archives keep only the seven functions of the module (localize, by its roots).
static const char *const proven_math_fast[] = {
    "math/src/float_math.c",
    "math/src/cm/acos.c", "math/src/cm/acosf.c", "math/src/cm/acosh.c", "math/src/cm/acoshf.c", "math/src/cm/asin.c",
    "math/src/cm/asinf.c", "math/src/cm/asinh.c", "math/src/cm/asinhf.c", "math/src/cm/atan.c", "math/src/cm/atan2.c",
    "math/src/cm/atan2f.c", "math/src/cm/atanf.c", "math/src/cm/atanh.c", "math/src/cm/atanhf.c",
    "math/src/cm/cbrt.c", "math/src/cm/cbrtf.c", "math/src/cm/cos.c", "math/src/cm/cosf.c", "math/src/cm/cosh.c",
    "math/src/cm/coshf.c", "math/src/cm/compoundf.c", "math/src/cm/cospi.c", "math/src/cm/cospif.c", "math/src/cm/erf.c", "math/src/cm/erfc.c",
    "math/src/cm/erfcf.c", "math/src/cm/erff.c", "math/src/cm/exp.c", "math/src/cm/exp10.c", "math/src/cm/exp10f.c",
    "math/src/cm/exp2.c", "math/src/cm/exp2f.c", "math/src/cm/expf.c", "math/src/cm/expm1.c", "math/src/cm/expm1f.c",
    "math/src/cm/hypot.c", "math/src/cm/hypotf.c", "math/src/cm/lgamma.c", "math/src/cm/lgammaf.c",
    "math/src/cm/log.c", "math/src/cm/log10.c", "math/src/cm/log10f.c", "math/src/cm/log1p.c", "math/src/cm/log1pf.c",
    "math/src/cm/log2.c", "math/src/cm/log2f.c", "math/src/cm/logf.c", "math/src/cm/pow.c", "math/src/cm/powf.c",
    "math/src/cm/rsqrt.c", "math/src/cm/rsqrtf.c", "math/src/cm/sin.c", "math/src/cm/sinf.c", "math/src/cm/sinh.c",
    "math/src/cm/sinhf.c", "math/src/cm/sinpi.c", "math/src/cm/sinpif.c", "math/src/cm/tan.c", "math/src/cm/tanf.c",
    "math/src/cm/tanh.c", "math/src/cm/tanhf.c", "math/src/cm/tanpi.c", "math/src/cm/tanpif.c",
    "math/src/cm/tgamma.c", "math/src/cm/tgammaf.c",
};
static const char *const proven_math_small[] = {"math/src/float_math.c"};

// Hosted builds of the library also carry proven's memory primitives and its UTF-16 strings:
// the portable files call them, and the core now calls those files. A freestanding build gets
// the first inline from the compiler (PROVEN_FREESTANDING) and leaves the second out
// (PROVEN_NO_U16STR). The library must link on its own.
// Since proven v0.120.0 hash.c folds its CRCs with the processor's carry-less multiply where it has one
// (platform/proven_sys_crc.c, hosted only; a freestanding build uses the tables).
static const char *const proven_lib_hosted[] = {"platform/proven_sys_mem.c", "src/proven/u16str.c",
                                                "platform/proven_sys_crc.c"};

// proven_c_lib files that need the operating system. Tools and tests link them; the
// library itself stays freestanding.
static const char *const proven_hosted[] = {
    "src/proven/alloc_check.c",  "src/proven/fs.c",            "src/proven/mmap.c",
    "src/proven/stream.c",       "src/proven/sysio.c",
    "platform/proven_sys_env.c", "platform/proven_sys_fs.c",   "platform/proven_sys_io.c",
    "platform/proven_sys_random.c", "platform/proven_sys_time.c",
};

// The threads of the loop (RFC-0020) go into the host library itself, so that a host that runs
// the loop links libpinax_host.a and libpinax.a and nothing else.
static const char *const proven_threads[] = {"platform/proven_sys_thread.c"};

// The standard host modules, the loop and its channels, and the command pnx (RFC-0015,
// RFC-0020): hosted, built on pinax.h.
static const char *const host_sources[] = {"src/host/pinax_host.c", "src/host/pinax_loop.c"};
// SQLite (RFC-0043): the module and the vendored amalgamation are members of libpinax_host.a that
// only a host which registers the module links. PNX_SQLITE=0 leaves both out (and pnx without it).
static const char *const sqlite_module = "src/host/pinax_sqlite.c";
static const char *const sqlite_amalgamation = "vendor/sqlite/sqlite3.c";
static bool sqlite_wanted(void) {
    const char *v = getenv("PNX_SQLITE");
    return !(v && strcmp(v, "0") == 0);
}
static const char *const pnx_sources[] = {"src/host/pnx_main.c", "src/host/pnx_fmt.c"};

static const char *const test_sources[] = {"tests/test_main.c"};
static const char *const loop_test_sources[] = {"tests/test_loop.c"};

// Public files and directories; `git ls-files` must stay inside.
static const char *const public_paths[] = {
    ".gitignore", "README.md", "README.ko.md", "LICENSE", "nob.c", "include/", "src/", "vendor/",
    "docs/spec/", "docs/manual/", "docs/tools/", // the standard and the manual (Korean and English)
    "docs/playground/", "docs/.nojekyll", // the playground (the Pages front page is made at publication)
    "docs/icon/", // the icon at every size and the favicon
    "docs/assets/", // the tab icon the web editions link (written by the document build)
    "benchmarks/", // programs that measure Pinax against Lua and LuaJIT (not part of the product)
};

typedef struct {
    const char *name;
    const char *cc;
    const char *ar;
    const char *exe;
    bool sanitize;
    bool debug;
    bool proofs; // PINAX_CHECK_PROOFS: a proven check that fires stops the program (RFC-0023)
    bool switch_dispatch; // PINAX_SWITCH_DISPATCH
} target_t;

static int run(const char *command) {
    fflush(stdout);
    int rc = system(command);
    if (rc != 0)
        fprintf(stderr, "nob: failed (%d): %s\n", rc, command);
    return rc == 0 ? 0 : 1;
}

static int mkdirs(const char *path) {
    char buf[1024];
    size_t n = strlen(path);
    if (n >= sizeof buf)
        return 1;
    memcpy(buf, path, n + 1);
    for (size_t i = 1; i <= n; ++i) {
        if (buf[i] == '/' || buf[i] == '\0') {
            char c = buf[i];
            buf[i] = '\0';
            make_dir(buf);
            buf[i] = c;
        }
    }
    return 0;
}

static bool exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    fclose(f);
    return true;
}

static void build_dir(char *out, size_t cap, const target_t *t) {
    snprintf(out, cap, "build/%s%s%s%s", t->name, t->sanitize ? "-asan" : (t->debug ? "-debug" : ""),
             t->proofs ? "-proofs" : "", t->switch_dispatch ? "-switch" : "");
}

static void object_path(char *out, size_t cap, const char *objdir, const char *source) {
    snprintf(out, cap, "%s/", objdir);
    size_t len = strlen(out);
    for (const char *p = source; *p && len + 1 < cap; ++p)
        out[len++] = (*p == '/') ? '_' : *p;
    out[len] = '\0';
    if (len >= 2 && out[len - 2] == '.' && out[len - 1] == 'c')
        out[len - 1] = 'o';
}

// A section a function and a section an object, so that a link keeps only what it reaches (D0126): the release
// archives (localize), the shared library, pnx, and a host that links with --gc-sections itself.
#define SECTIONS " -ffunction-sections -fdata-sections"
// What a whole link adds for it; Apple's linker has another name for it and goes without.
#if defined(__APPLE__)
#define GC_LINK ""
#else
#define GC_LINK " -Wl,--gc-sections"
#endif
static const char *mode_flags(const target_t *t) {
    static char buf[320];
    // win64: no .refptr sections, which are shared between objects and which localize_pe could not take out
    snprintf(buf, sizeof buf, "%s%s %s%s%s", strcmp(t->exe, ".exe") == 0 ? "-mcmodel=small " : "", t->debug || t->sanitize ? "-O0 -g" : "-O2" SECTIONS,
             t->sanitize ? "-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" : "",
             t->proofs ? " -DPINAX_CHECK_PROOFS" : "", t->switch_dispatch ? " -DPINAX_SWITCH_DISPATCH" : "");
    return buf;
}

// The parts a build of the library may have or not (D0122 to D0127; src/pinax_config.h): the six optional standard
// modules, the compiler, what exported code runs through, and the fast forms (with their tables) of float text and crc32.
// An edition is a set of them: min none, mid the compiler and the fast forms, max all. PINAX_WITH=json,compiler adds
// to the edition, PINAX_WITHOUT=sheet takes from it (modules names the six at once). `./nob core --edition=E` builds that library;
// every other command builds max less PINAX_WITHOUT. PINAX_NO is PINAX_WITHOUT's older name ("all" in it: modules).
static const char *const part_names[] = {"rex", "json", "csv", "sheet", "toml", "md", "compiler", "native", "fast_float", "fast_crc", "failure_trace"};
enum { PARTS_MODULES = 63, PART_COMPILER = 64, PART_NATIVE = 128, PART_FAST_FLOAT = 256, PART_FAST_CRC = 512, PART_FAILURE_TRACE = 1024, PARTS_ALL = 2047,
       EDITION_MIN = 0, EDITION_MID = PART_COMPILER | PART_FAST_FLOAT | PART_FAST_CRC | PART_FAILURE_TRACE, EDITION_MAX = PARTS_ALL };
static unsigned build_parts = PARTS_ALL; // of every command but core; set in main
static bool parts_of(const char *var, unsigned *out) { // the parts an environment variable names
    const char *list = getenv(var);
    *out = 0;
    if (!list || !*list)
        return true;
    for (const char *p = list;; ++p) {
        const size_t n = strcspn(p, ",");
        bool         known = (n == 7 && strncmp(p, "modules", 7) == 0) || (n == 3 && strncmp(p, "all", 3) == 0);
        if (known)
            *out |= PARTS_MODULES;
        for (size_t k = 0; k < COUNT(part_names); ++k)
            if (strlen(part_names[k]) == n && strncmp(p, part_names[k], n) == 0) {
                *out |= 1u << k;
                known = true;
            }
        if (!known) {
            fprintf(stderr, "nob: %s: no part is named '%.*s'; the parts are", var, (int)n, p);
            for (size_t k = 0; k < COUNT(part_names); ++k)
                fprintf(stderr, " %s", part_names[k]);
            fprintf(stderr, " (modules: the first six)\n");
            return false;
        }
        p += n;
        if (!*p)
            return true;
    }
}
static const char *part_flags(unsigned parts) { // for Pinax's own files
    static char buf[400];
    buf[0] = '\0';
    for (size_t k = 0; k < COUNT(part_names); ++k) {
        if (parts & 1u << k)
            continue;
        const bool  fast = strncmp(part_names[k], "fast_", 5) == 0;
        const char *m = part_names[k] + (fast ? 5 : 0);
        size_t      len = strlen(buf);
        snprintf(buf + len, sizeof buf - len, " -DPINAX_%s_", fast ? "SMALL" : "NO");
        for (len = strlen(buf); *m && len + 1 < sizeof buf; ++m, ++len)
            buf[len] = (char)toupper((unsigned char)*m);
        buf[len] = '\0';
    }
    return buf;
}

static const char *own_flags(const target_t *t) {
    static char buf[768];
    snprintf(buf, sizeof buf, "-std=c23 -Wall -Wextra -pedantic -Werror %s -Iinclude -Isrc -Ivendor/proven/include -Ivendor/proven/math/include%s",
             mode_flags(t), part_flags(build_parts));
    return buf;
}

// The command pnx: in the sanitize build its allocator is proven's checked one, and a run that
// does not give back every block it took ends with status 2 (the pnx cases see it).
static const char *pnx_flags(const target_t *t) {
    static char buf[600];
    snprintf(buf, sizeof buf, "%s%s", own_flags(t), t->sanitize ? " -DPROVEN_ALLOC_CHECK" : "");
    return buf;
}

// proven's files, with the fast forms that `parts` has. Small float text is 34 KB less, small crc32 7 KB. CRC-64 keeps one table of eight in every build: Pinax has no
// CRC-64, and only the probe of the processor's carry-less multiply reads it.
static const char *proven_flags_of(const target_t *t, unsigned parts) {
    static char buf[640];
    snprintf(buf, sizeof buf, "-std=c23 -Wall -Wextra -Werror %s -Ivendor/proven/include -Ivendor/proven/math/include -Ivendor/proven/platform -DPROVEN_CRC64_SMALL=1%s%s",
             mode_flags(t), parts & PART_FAST_FLOAT ? "" : " -DPROVEN_FLOAT_DECIMAL_SMALL=1",
             parts & PART_FAST_CRC ? "" : " -DPROVEN_CRC32_SMALL=1");
    return buf;
}
static const char *proven_flags(const target_t *t) { return proven_flags_of(t, build_parts); }

// Compile `sources` (relative to `root`, "" for the project) and append the objects to `objs`.
static int compile_set(const target_t *t, const char *flags, const char *root, const char *const *sources,
                       size_t n, const char *objdir, char *objs, size_t objs_cap) {
    for (size_t i = 0; i < n; ++i) {
        char src[512], obj[1024], cmd[4096];
        snprintf(src, sizeof src, "%s%s", root, sources[i]);
        object_path(obj, sizeof obj, objdir, src);
        snprintf(cmd, sizeof cmd, "%s %s -c %s -o %s", t->cc, flags, src, obj);
        if (run(cmd))
            return 1;
        size_t len = strlen(objs);
        if (len + strlen(obj) + 2 >= objs_cap)
            return 1;
        snprintf(objs + len, objs_cap - len, " %s", obj);
    }
    return 0;
}

// A file compiled with its own flags and kept: skipped while the object is newer than the source and
// the compiler and flags are the ones written beside it. SQLite's amalgamation is 270000 lines.
static int compile_cached(const target_t *t, const char *flags, const char *src, const char *obj) {
    char stamp[1100], want[2048], have[2048] = "", cmd[4096];
    snprintf(stamp, sizeof stamp, "%s.flags", obj);
    snprintf(want, sizeof want, "%s %s\n", t->cc, flags);
    FILE *f = fopen(stamp, "rb");
    if (f) {
        size_t n = fread(have, 1, sizeof have - 1, f);
        have[n] = '\0';
        fclose(f);
    }
    struct stat so, oo;
    if (stat(src, &so) == 0 && stat(obj, &oo) == 0 && oo.st_mtime >= so.st_mtime && strcmp(have, want) == 0) {
        printf("nob: kept %s\n", obj);
        return 0;
    }
    snprintf(cmd, sizeof cmd, "%s %s -c %s -o %s", t->cc, flags, src, obj);
    if (run(cmd))
        return 1;
    f = fopen(stamp, "wb");
    if (f) {
        fputs(want, f);
        fclose(f);
    }
    return 0;
}

// sqlite3.c: not Pinax's flags (it is third-party code, not edited, not warned about), -O2 even in a
// sanitizing build, and the options of RFC-0043 section 8. One object per target, for every variant.
static const char *sqlite_flags(void) {
    return "-O2 -w" SECTIONS " -std=gnu11 -DSQLITE_THREADSAFE=2 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DQS=0 "
           "-DSQLITE_OMIT_DEPRECATED -DSQLITE_OMIT_SHARED_CACHE -DSQLITE_DEFAULT_MEMSTATUS=1 -DSQLITE_USE_ALLOCA "
           "-DSQLITE_DEFAULT_FOREIGN_KEYS=1 -DSQLITE_ENABLE_MATH_FUNCTIONS";
}

// ---- the deliverable archives (RFC-0058 C1, C2; D0116) --------------------------------------------------------
// The archives in build/<target>/ keep every name: pnx, the tests and the scripts link them. The ones a host is
// given are build/<target>/release/: each a partial link of what the public names need, in which only those
// names stay global; the core's own names (pnx_) that exported code calls are renamed pinax__ and stay global,
// outside the promise; proven's and SQLite's become local, so a host may link its own copies of either.

// The tool of the same toolchain as the target's archiver: "ar" -> "nm", "x86_64-w64-mingw32-ar" -> "...-nm".
static void tool_of(const target_t *t, const char *tool, char *out, size_t cap) {
    size_t n = strlen(t->ar);
    if (n >= 2 && strcmp(t->ar + n - 2, "ar") == 0)
        snprintf(out, cap, "%.*s%s", (int)(n - 2), t->ar, tool);
    else
        snprintf(out, cap, "%s", tool);
}

// The functions a header marks with `macro` (PINAX_API, PINAX_HOST_API), one name a line into `out`.
static int public_names(const char *header, const char *macro, FILE *out, const char *skip_prefix) {
    FILE *f = fopen(header, "r");
    if (!f)
        return 1;
    char line[1024];
    const size_t m = strlen(macro);
    while (fgets(line, sizeof line, f)) {
        const char *p = line;
        while (*p == ' ')
            ++p;
        if (strncmp(p, macro, m) != 0 || (p[m] != ' ' && p[m] != '\t'))
            continue;
        const char *open = strchr(p, '(');
        if (!open)
            continue;
        const char *end = open;
        while (end > p && (end[-1] == ' '))
            --end;
        const char *start = end;
        while (start > p && (isalnum((unsigned char)start[-1]) || start[-1] == '_'))
            --start;
        if (end > start && (!skip_prefix || strncmp(start, skip_prefix, strlen(skip_prefix)) != 0))
            fprintf(out, "%.*s\n", (int)(end - start), start);
    }
    fclose(f);
    return 0;
}

// MinGW's ld -r --gc-sections writes an object no host can link (binutils 2.44: references to sections it dropped, the
// archives of math in 0.38.0). So on win64 that link only says which sections nothing reaches; they, and the unwind
// data of each function among them, are taken out of copies of the objects, and those are linked with a plain -r.
// Arguments: cc ar objcopy work-directory roots-option-file out.o archive...
static const char localize_pe[] =
    "set -e\n"
    "cc=$1 ar=$2 objcopy=$3 w=$4 at=$5 out=$6; shift 6\n"
    "objdump=${objcopy%objcopy}objdump\n"
    "rm -rf \"$w\"; mkdir -p \"$w\"\n"
    "LC_ALL=C $cc -r -nostdlib -Wl,--gc-sections,--print-gc-sections -Wl,@$at \"$@\" -o \"$w/probe.o\" 2> \"$w/log\" || { cat \"$w/log\" >&2; exit 1; }\n"
    "# a section shared between objects ([name] after it) cannot be taken out of one of them; none is made (-mcmodel=small)\n"
    "if grep 'removing unused section.*\\[' \"$w/log\" >&2; then echo \"nob: a shared section nothing reaches\" >&2; exit 1; fi\n"
    "# the relocations of an object, one a line, of the sections not in the file skip\n"
    "relocs() { $objdump -r \"$2\" | awk -v skip=\"$1\" 'BEGIN { while ((getline l < skip) > 0) gone[l] = 1 } /^RELOCATION RECORDS FOR/ { s = substr($4, 2, length($4) - 3); next } NF == 3 && $1 != \"OFFSET\" && !(s in gone) { print s, $0 } NF == 3 && (s in gone) { next }'; }\n"
    "new=\n"
    "for a in \"$@\"; do\n"
    "  b=$(basename \"$a\" .a); mkdir \"$w/$b\"; abs=$(cd \"$(dirname \"$a\")\" && pwd)/$(basename \"$a\"); (cd \"$w/$b\" && $ar x \"$abs\")\n"
    "  awk -v L=\"/$b.a(\" '/removing unused section/ { split($0, q, \"\\047\"); if (index(q[4], L)) { o = q[4]; sub(/.*\\(/, \"\", o); sub(/\\)$/, \"\", o); print o, q[2] } }' \"$w/log\" | sort -u > \"$w/$b.list\"\n"
    "  for o in $(cut -d' ' -f1 \"$w/$b.list\" | sort -u); do\n"
    "    awk -v o=\"$o\" '$1 == o { print $2; if ($2 ~ /^\\.text/) { r = substr($2, 6); print \".pdata\" r; print \".xdata\" r } }' \"$w/$b.list\" > \"$w/gone\"\n"
    "    sed 's/^/--remove-section=/' \"$w/gone\" > \"$w/opts\"\n"
    "    relocs \"$w/gone\" \"$w/$b/$o\" > \"$w/before\"\n"
    "    $objcopy \"@$w/opts\" \"$w/$b/$o\"\n"
    "    relocs \"$w/gone\" \"$w/$b/$o\" > \"$w/after\"\n"
    "    # objcopy drops, without a word, the relocations of what it keeps to what it takes out\n"
    "    cmp -s \"$w/before\" \"$w/after\" || { echo \"nob: $o: a section that is kept refers to one taken out\" >&2; diff \"$w/before\" \"$w/after\" | head -5 >&2; exit 1; }\n"
    "  done\n"
    "  (cd \"$w\" && rm -f \"$b.a\" && $ar rcs \"$b.a\" \"$b\"/*); new=\"$new $w/$b.a\"\n"
    "done\n"
    "$cc -r -nostdlib -Wl,@$at $new -o \"$out\"\n"
    "rm -rf \"$w\"\n";

// in: archives; roots: a file of the names to pull and keep; out: the archive written. rename_core: the pnx_
// names left global become pinax__.
// Sections no root reaches are left out (D0126).
static int localize(const target_t *t, const char *in, const char *roots, bool rename_core, const char *out) {
    char nm[256], objcopy[256], cmd[4096], at[600], whole[600], keep[600], ren[600], local[600];
    tool_of(t, "nm", nm, sizeof nm);
    tool_of(t, "objcopy", objcopy, sizeof objcopy);
    // the files of the step beside release/, in release-work/: release/ holds only what is given
    char work[500];
    const char *slash = strrchr(out, '/');
    snprintf(work, sizeof work, "%.*s-work%s", (int)(slash - out), out, slash);
    snprintf(at, sizeof at, "%s.ld", work);
    snprintf(whole, sizeof whole, "%s.whole.o", work);
    snprintf(local, sizeof local, "%s.local.o", work);
    snprintf(keep, sizeof keep, "%s.keep", work);
    snprintf(ren, sizeof ren, "%s.rename", work);
    // the linker options file: -u for each root, so that only what they need is pulled from the archives
    // (and .need, for link_check: the same names as the archive gives them, each of which must be defined)
    snprintf(cmd, sizeof cmd, "sed 's/^/-u /' %s > %s && sed '%ss/^/--require-defined=/' %s > %s.need", roots, at,
             rename_core ? "s/^pnx_/pinax__/;" : "", roots, work);
    if (run(cmd))
        return 1;
    if (strcmp(t->exe, ".exe") == 0) {
        char script[600];
        snprintf(script, sizeof script, "%s.pe.sh", work);
        FILE *f = fopen(script, "w");
        if (!f)
            return 1;
        fputs(localize_pe, f);
        fclose(f);
        snprintf(cmd, sizeof cmd, "sh %s %s %s %s %s.pe %s %s %s", script, t->cc, t->ar, objcopy, work, at, whole, in);
    } else {
        snprintf(cmd, sizeof cmd, "%s -r -nostdlib -Wl,--gc-sections -Wl,@%s %s -o %s", t->cc, at, in, whole);
    }
    if (run(cmd))
        return 1;
    snprintf(cmd, sizeof cmd, "%s -g --defined-only %s | awk 'NF==3 && $3 ~ /^pnx_/ {print $3\" pinax__\"substr($3,5)}' > %s",
             nm, whole, ren);
    if (run(cmd))
        return 1;
    if (!rename_core && run(strcat(strcpy(cmd, ": > "), ren)))
        return 1;
    snprintf(cmd, sizeof cmd, "{ cat %s; awk '{print $2}' %s; } > %s", roots, ren, keep);
    if (run(cmd))
        return 1;
    snprintf(cmd, sizeof cmd, "%s --keep-global-symbols=%s --redefine-syms=%s %s %s && rm -f %s && %s rcs %s %s",
             objcopy, keep, ren, whole, local, out, t->ar, out, local);
    return run(cmd);
}

// Links an empty program that needs every name of the archives' roots, as a host would (T132): an archive that cannot be
// linked fails here, on a cross target too.
static int link_check(const target_t *t, const char *work, const char *name, const char *options, const char *archives) {
    char cmd[4000];
    if (t->sanitize) // a sanitized archive is not given to a host
        return 0;
    snprintf(cmd, sizeof cmd,
             "echo 'int main(void) { return 0; }' > %s/%s.c && %s -o %s/%s%s %s/%s.c %s %s %s", work, name, t->cc, work, name,
             t->exe, work, name, options, archives, strcmp(t->exe, ".exe") == 0 ? "-static -lbcrypt" : "-lm -ldl -pthread");
    if (run(cmd)) {
        fprintf(stderr, "nob: a host cannot link %s\n", archives);
        return 1;
    }
    return 0;
}

// An archive of several members, one for each name: each member is what that name alone reaches, whole, every other
// name local. A host links the members whose names it calls (their shared parts are in each).
static int localize_members(const target_t *t, const char *in, const char *rel, const char *lib, const char *const *names, size_t n) {
    char roots[500], part[500], cmd[6000], objs[3000] = "";
    for (size_t k = 0; k < n; ++k) {
        snprintf(roots, sizeof roots, "%s-work/%s_%zu.roots", rel, lib, k);
        FILE *f = fopen(roots, "w");
        if (!f)
            return 1;
        fprintf(f, "%s\n", names[k]);
        fclose(f);
        snprintf(part, sizeof part, "%s/%s_%zu.part.a", rel, lib, k);
        if (localize(t, in, roots, false, part))
            return 1;
        remove(part);
        char member[600];
        snprintf(member, sizeof member, "%s-work/%s_%s.o", rel, lib, names[k] + strlen("pinax_host_register_"));
        snprintf(cmd, sizeof cmd, "mv %s-work/%s_%zu.part.a.local.o %s", rel, lib, k, member);
        if (run(cmd))
            return 1;
        snprintf(objs + strlen(objs), sizeof objs - strlen(objs), " %s", member);
    }
    snprintf(cmd, sizeof cmd, "rm -f %s/%s.a && %s rcs %s/%s.a%s && cat", rel, lib, t->ar, rel, lib, objs);
    for (size_t k = 0; k < n; ++k)
        snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd), " %s-work/%s_%zu.part.a.need", rel, lib, k);
    snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd), " > %s-work/%s.a.need", rel, lib);
    return run(cmd);
}

static int build_release_libs(const target_t *t, const char *dir) {
    char rel[300], wrk[320], roots[400], cmd[2000], in[1200], out[400];
    { // the step needs the toolchain's objcopy and nm (GNU binutils or LLVM's); without them pnx still builds
        char objcopy[256], probe[600];
        tool_of(t, "objcopy", objcopy, sizeof objcopy);
        snprintf(probe, sizeof probe, "%s --version >/dev/null 2>&1", objcopy);
        if (system(probe) != 0) {
            printf("nob: no %s: build/%s/release/ (the archives a host is given) is not built\n", objcopy, t->name);
            return 0;
        }
    }
    snprintf(rel, sizeof rel, "%s/release", dir);
    snprintf(wrk, sizeof wrk, "%s/release-work", dir);
    run(strcat(strcat(strcpy(cmd, "rm -rf "), rel), "/*.roots"));
    mkdirs(rel);
    mkdirs(wrk);
    // the core: the functions of pinax.h
    snprintf(roots, sizeof roots, "%s/libpinax.roots", wrk);
    FILE *f = fopen(roots, "w");
    if (!f || public_names("include/pinax.h", "PINAX_API", f, NULL))
        return 1;
    fclose(f);
    snprintf(in, sizeof in, "%s/libpinax.a", dir);
    // and every name of the core's own, so that the archive defines what pinax.c defines and pinax_native.h names
    char nm[256];
    tool_of(t, "nm", nm, sizeof nm);
    snprintf(cmd, sizeof cmd, "%s -g --defined-only %s | awk 'NF==3 && $3 ~ /^pnx_/ {print $3}' | sort -u >> %s", nm, in, roots);
    if (run(cmd))
        return 1;
    snprintf(out, sizeof out, "%s/libpinax.a", rel);
    if (localize(t, in, roots, true, out))
        return 1;
    // the host library without SQLite, and SQLite on its own (RFC-0058 C2)
    snprintf(roots, sizeof roots, "%s/libpinax_host.roots", wrk);
    f = fopen(roots, "w");
    if (!f || public_names("src/host/pinax_host.h", "PINAX_HOST_API", f, "pinax_host_sqlite") ||
        public_names("src/host/pinax_loop.h", "PINAX_HOST_API", f, NULL))
        return 1;
    fclose(f);
    snprintf(cmd, sizeof cmd, "grep -v '^pinax_host_register_\\(sqlite\\|math\\|math_more\\|date\\|utf8\\|rng\\|txt\\|fs\\|calls\\)$' %s > %s.tmp && mv %s.tmp %s", roots,
             roots, roots, roots);
    if (run(cmd))
        return 1;
    snprintf(in, sizeof in, "%s/libpinax_host.a", dir);
    snprintf(out, sizeof out, "%s/libpinax_host.a", rel);
    if (localize(t, in, roots, false, out))
        return 1;
    if (sqlite_wanted()) {
        snprintf(roots, sizeof roots, "%s/libpinax_sqlite.roots", wrk);
        f = fopen(roots, "w");
        if (!f)
            return 1;
        fputs("pinax_host_register_sqlite\npinax_host_sqlite_limits\n", f);
        fclose(f);
        snprintf(out, sizeof out, "%s/libpinax_sqlite.a", rel);
        if (localize(t, in, roots, false, out))
            return 1;
    }
    // math in two flavours (D0121), each whole: its own copy of proven's float_ops, every name but the one
    // function local, so that either links beside the static core, the shared one or pinax.c. Its extension is a
    // member of its own (RFC-0060).
    static const char *const math_names[] = {"pinax_host_register_math", "pinax_host_register_math_more"};
    char small_in[1600];
    snprintf(small_in, sizeof small_in, "%s/libpinax_math_small.a %s", dir, in);
    if (localize_members(t, in, rel, "libpinax_math", math_names, COUNT(math_names)) ||
        localize_members(t, small_in, rel, "libpinax_math_small", math_names, COUNT(math_names)))
        return 1;
    // the modules of RFC-0060: with small float text (PART_FAST_FLOAT off), since txt prints a fixed number of digits
    static const char *const more_names[] = {"pinax_host_register_date", "pinax_host_register_utf8", "pinax_host_register_rng",
                                             "pinax_host_register_txt", "pinax_host_register_fs", "pinax_host_register_calls"};
    char more_in[1600], more_dir[400];
    static char more_objs[4096], more_cmd[8000];
    static const char *const more_proven[] = {"src/proven/float_decimal.c", "src/proven/float_format.c"};
    snprintf(more_dir, sizeof more_dir, "%s/obj-more", dir);
    mkdirs(more_dir);
    more_objs[0] = '\0';
    if (compile_set(t, proven_flags_of(t, build_parts & ~(unsigned)PART_FAST_FLOAT), "vendor/proven/", more_proven, COUNT(more_proven),
                    more_dir, more_objs, sizeof more_objs))
        return 1;
    snprintf(more_cmd, sizeof more_cmd, "rm -f %s/more.a && %s rcs %s/more.a%s", more_dir, t->ar, more_dir, more_objs);
    if (run(more_cmd))
        return 1;
    snprintf(more_in, sizeof more_in, "%s/more.a %s", more_dir, in);
    if (localize_members(t, more_in, rel, "libpinax_more", more_names, COUNT(more_names)))
        return 1;
    for (int k = 0; k < 2; ++k) { // everything, with each of the two math archives
        char opts[1200], libs[1600];
        snprintf(opts, sizeof opts, "-Wl,@%s/libpinax.a.need -Wl,@%s/libpinax_host.a.need -Wl,@%s/libpinax_math.a.need -Wl,@%s/libpinax_more.a.need%s%s%s", wrk, wrk, wrk, wrk,
                 sqlite_wanted() ? " -Wl,@" : "", sqlite_wanted() ? wrk : "", sqlite_wanted() ? "/libpinax_sqlite.a.need" : "");
        snprintf(libs, sizeof libs, "%s%s %s/libpinax_math%s.a %s/libpinax_more.a %s/libpinax_host.a %s/libpinax.a", sqlite_wanted() ? rel : "",
                 sqlite_wanted() ? "/libpinax_sqlite.a" : "", rel, k ? "_small" : "", rel, rel, rel);
        if (link_check(t, wrk, k ? "link_small" : "link_all", opts, libs))
            return 1;
    }
    printf("nob: built %s (libpinax.a, libpinax_host.a%s, libpinax_math.a, libpinax_math_small.a, libpinax_more.a: only the public names "
           "global)\n", rel, sqlite_wanted() ? ", libpinax_sqlite.a" : "");
    return 0;
}

static int build_lib(const target_t *t, char *lib, size_t lib_cap, char *hosted_objs, size_t hosted_cap) {
    char dir[256], objdir[300];
    build_dir(dir, sizeof dir, t);
    snprintf(objdir, sizeof objdir, "%s/obj", dir);
    mkdirs(objdir);

    static char objs[16384];
    objs[0] = '\0';
    if (compile_set(t, own_flags(t), "", core_sources, core_count, objdir, objs, sizeof objs) ||
        compile_set(t, proven_flags(t), "vendor/proven/", proven_portable, COUNT(proven_portable), objdir, objs,
                    sizeof objs) ||
        compile_set(t, proven_flags(t), "vendor/proven/", proven_lib_hosted, COUNT(proven_lib_hosted), objdir, objs,
                    sizeof objs))
        return 1;

    snprintf(lib, lib_cap, "%s/libpinax.a", dir);
    static char cmd[60000];
    snprintf(cmd, sizeof cmd, "rm -f %s && %s rcs %s%s", lib, t->ar, lib, objs);
    if (run(cmd))
        return 1;

    hosted_objs[0] = '\0';
    if (compile_set(t, proven_flags(t), "vendor/proven/", proven_hosted, COUNT(proven_hosted), objdir, hosted_objs,
                    hosted_cap))
        return 1;
    printf("nob: built %s\n", lib);

    // libpinax_host.a and pnx; a public checkout always has them
    static char host_objs[32768], pnx_objs[4096];
    char host_lib[512], pnx[512];
    host_objs[0] = pnx_objs[0] = '\0';
    static char host_flags[640], main_flags[700];
    snprintf(host_flags, sizeof host_flags, "%s -Ivendor/sqlite", own_flags(t));
    snprintf(main_flags, sizeof main_flags, "%s%s", pnx_flags(t), sqlite_wanted() ? " -Ivendor/sqlite" : " -DPNX_NO_SQLITE");
    if (compile_set(t, own_flags(t), "", host_sources, COUNT(host_sources), objdir, host_objs, sizeof host_objs) ||
        compile_set(t, main_flags, "", pnx_sources, COUNT(pnx_sources), objdir, pnx_objs, sizeof pnx_objs))
        return 1;
    if (sqlite_wanted()) {
        char cache[300], obj[400], sql_flags[900];
        snprintf(sql_flags, sizeof sql_flags, "%s%s", strcmp(t->exe, ".exe") == 0 ? "-mcmodel=small " : "", sqlite_flags()); // mode_flags
        snprintf(cache, sizeof cache, "build/%s-sqlite", t->name);
        mkdirs(cache);
        snprintf(obj, sizeof obj, "%s/sqlite3.o", cache);
        if (compile_set(t, host_flags, "", &sqlite_module, 1, objdir, host_objs, sizeof host_objs) ||
            compile_cached(t, sql_flags, sqlite_amalgamation, obj))
            return 1;
        size_t len = strlen(host_objs);
        snprintf(host_objs + len, sizeof host_objs - len, " %s", obj);
    }
    if (compile_set(t, proven_flags(t), "vendor/proven/", proven_threads, COUNT(proven_threads), objdir, host_objs,
                    sizeof host_objs))
        return 1;
    // The module math (D0121): in the host library of the tree with the fast path, for pnx and the tests; the
    // release step takes it out into libpinax_math.a. The small path goes into an archive of its own beside it.
    {
        static char small_objs[2048], fast_objs[16384];
        small_objs[0] = fast_objs[0] = '\0';
        char small_dir[400], small_flags[800], small_lib[512], fast_lib[512], fast_flags[800];
        static char mcmd[40000];
        snprintf(small_dir, sizeof small_dir, "%s/obj-math-small", dir);
        mkdirs(small_dir);
        snprintf(small_flags, sizeof small_flags, "%s -DPROVEN_FLOAT_MATH_SMALL=1", proven_flags(t));
        snprintf(fast_flags, sizeof fast_flags, "%s", proven_flags(t));
        if (compile_set(t, own_flags(t), "", &math_module, 1, objdir, fast_objs, sizeof fast_objs) ||
            compile_set(t, own_flags(t), "", &math_more_module, 1, objdir, fast_objs, sizeof fast_objs) ||
            compile_set(t, own_flags(t), "", more_modules, COUNT(more_modules), objdir, host_objs, sizeof host_objs) ||
            compile_set(t, fast_flags, "vendor/proven/", proven_math_fast, COUNT(proven_math_fast), objdir, fast_objs,
                        sizeof fast_objs) ||
            compile_set(t, own_flags(t), "", &math_module, 1, small_dir, small_objs, sizeof small_objs) ||
            compile_set(t, own_flags(t), "", &math_more_module, 1, small_dir, small_objs, sizeof small_objs) ||
            compile_set(t, small_flags, "vendor/proven/", proven_math_small, COUNT(proven_math_small), small_dir, small_objs,
                        sizeof small_objs))
            return 1;
        snprintf(small_lib, sizeof small_lib, "%s/libpinax_math_small.a", dir);
        snprintf(fast_lib, sizeof fast_lib, "%s/libpinax_math.a", dir); // for the tests; they link no host library
        snprintf(mcmd, sizeof mcmd, "rm -f %s %s && %s rcs %s%s && %s rcs %s%s", small_lib, fast_lib, t->ar, small_lib,
                 small_objs, t->ar, fast_lib, fast_objs);
        if (run(mcmd))
            return 1;
        size_t len = strlen(host_objs);
        snprintf(host_objs + len, sizeof host_objs - len, "%s", fast_objs);
    }
    // The host library is whole: a host links libpinax_host.a and then libpinax.a, nothing more.
    // It carries the parts of proven that touch the system and, again, the portable ones they
    // call (random calls back into the system's random): a linker reads an archive once, but
    // goes round inside one archive until nothing more can be found there.
    static char proven_objs[8192];
    proven_objs[0] = '\0';
    for (size_t k = 0; k < COUNT(proven_portable) + COUNT(proven_lib_hosted); ++k) {
        char src[512], obj[1024];
        snprintf(src, sizeof src, "vendor/proven/%s",
                 k < COUNT(proven_portable) ? proven_portable[k] : proven_lib_hosted[k - COUNT(proven_portable)]);
        object_path(obj, sizeof obj, objdir, src);
        size_t len = strlen(proven_objs);
        snprintf(proven_objs + len, sizeof proven_objs - len, " %s", obj);
    }
    snprintf(host_lib, sizeof host_lib, "%s/libpinax_host.a", dir);
    snprintf(cmd, sizeof cmd, "rm -f %s && %s rcs %s%s%s%s", host_lib, t->ar, host_lib, host_objs, hosted_objs,
             proven_objs);
    if (run(cmd))
        return 1;
    snprintf(pnx, sizeof pnx, "%s/pnx%s", dir, t->exe);
    snprintf(cmd, sizeof cmd, "%s %s%s -o %s%s %s %s %s", t->cc, t->sanitize ? "-fsanitize=address,undefined" : "", GC_LINK, pnx,
             pnx_objs, host_lib, lib, strcmp(t->exe, ".exe") == 0 ? "-static -lbcrypt" : "-lm -ldl -pthread");
    if (run(cmd))
        return 1;
    printf("nob: built %s\n", pnx);
    // the same pnx with the small math (D0121), for tests/tools/math_check.py: the archive comes first
    snprintf(cmd, sizeof cmd, "%s %s -o %s/pnx-math-small%s%s %s/libpinax_math_small.a %s %s %s", t->cc,
             t->sanitize ? "-fsanitize=address,undefined" : "", dir, t->exe, pnx_objs, dir, host_lib, lib,
             strcmp(t->exe, ".exe") == 0 ? "-static -lbcrypt" : "-lm -ldl -pthread");
    if (run(cmd))
        return 1;
    if (!t->sanitize && build_release_libs(t, dir))
        return 1;
    return 0;
}

// The core as a shared library (RFC-0058 E, D0116): its own -fPIC objects, only the functions of pinax.h
// exported (-fvisibility=hidden; on win64 the ones PINAX_API marks dllexport). Linux: libpinax.so.1.MINOR.PATCH,
// soname libpinax.so.<PINAX_ABI>, and the links libpinax.so.1 and libpinax.so; win64: pinax.dll, its import
// library libpinax.dll.a and pinax.def. A host compiles with -DPINAX_SHARED on win64 (dllimport). Exported code
// never links it (C3). On the native target the contract and the embedding example run against it.
static int cmd_shared(const target_t *t) {
    char dir[256], objdir[400], cmd[20000], own[1200], prov[1200];
    build_dir(dir, sizeof dir, t);
    snprintf(objdir, sizeof objdir, "%s/shared/obj", dir);
    mkdirs(objdir);
    const bool win = strcmp(t->exe, ".exe") == 0;
    snprintf(own, sizeof own, "%s -fPIC -fvisibility=hidden -DPINAX_SHARED -DPINAX_BUILDING", own_flags(t));
    snprintf(prov, sizeof prov, "%s -fPIC -fvisibility=hidden", proven_flags(t));
    static char objs[16384];
    objs[0] = '\0';
    if (compile_set(t, own, "", core_sources, core_count, objdir, objs, sizeof objs) ||
        compile_set(t, prov, "vendor/proven/", proven_portable, COUNT(proven_portable), objdir, objs, sizeof objs) ||
        compile_set(t, prov, "vendor/proven/", proven_lib_hosted, COUNT(proven_lib_hosted), objdir, objs, sizeof objs))
        return 1;
    // a shared library takes every object whole, so the system parts that proven's random and time call come too
    static const char *const shared_system[] = {"platform/proven_sys_time.c", "platform/proven_sys_random.c",
                                                "platform/proven_sys_thread.c"};
    if (compile_set(t, prov, "vendor/proven/", shared_system, COUNT(shared_system), objdir, objs, sizeof objs))
        return 1;
    char out[512];
    if (win) {
        snprintf(out, sizeof out, "%s/shared/pinax.dll", dir);
        snprintf(cmd, sizeof cmd, "%s -shared" GC_LINK " -o %s%s -Wl,--out-implib,%s/shared/libpinax.dll.a "
                 "-Wl,--output-def,%s/shared/pinax.def -static-libgcc -lbcrypt", t->cc, out, objs, dir, dir);
    } else {
        snprintf(out, sizeof out, "%s/shared/libpinax.so.%d.%d.%d", dir, PINAX_ABI_OF_HEADER, PINAX_MINOR_OF_HEADER,
                 PINAX_PATCH_OF_HEADER);
        snprintf(cmd, sizeof cmd, "%s -shared" GC_LINK " -o %s%s -Wl,-soname,libpinax.so.%d -Wl,--no-undefined -lm -pthread && ln -sf libpinax.so.%d.%d.%d "
                 "%s/shared/libpinax.so.%d && ln -sf libpinax.so.%d %s/shared/libpinax.so", t->cc, out, objs,
                 PINAX_ABI_OF_HEADER, PINAX_ABI_OF_HEADER, PINAX_MINOR_OF_HEADER, PINAX_PATCH_OF_HEADER, dir,
                 PINAX_ABI_OF_HEADER, PINAX_ABI_OF_HEADER, dir);
    }
    if (run(cmd))
        return 1;
    // what it exports: the functions of pinax.h, nothing else
    char nm[256];
    tool_of(t, "nm", nm, sizeof nm);
    if (!win) {
        snprintf(cmd, sizeof cmd, "test -z \"$(%s -D --defined-only %s | awk 'NF==3 && $2 ~ /[TDBR]/ && $3 !~ /^pinax_/')\"",
                 nm, out);
        if (run(cmd)) {
            fprintf(stderr, "nob: %s exports a name that is not pinax_\n", out);
            return 1;
        }
    }
    printf("nob: built %s\n", out);
    if (strcmp(t->name, "native") != 0 || t->sanitize)
        return 0;
    snprintf(cmd, sizeof cmd, "%s -std=c23 -Wall -Wextra -Werror -Iinclude docs/spec/examples/19-contract.c -L%s/shared -lpinax "
             "-Wl,-rpath,'$ORIGIN' -o %s/shared/contract && ./%s/shared/contract", t->cc, dir, dir, dir);
    if (run(cmd))
        return 1;
    if (exists("tests/embed/host_min.c")) {
        snprintf(cmd, sizeof cmd, "%s -std=c99 -Wall -Wextra -Werror -Iinclude tests/embed/host_min.c -L%s/shared -lpinax "
                 "-Wl,-rpath,'$ORIGIN' -o %s/shared/host_min && test \"$(./%s/shared/host_min)\" = 42", t->cc, dir, dir, dir);
        if (run(cmd))
            return 1;
    }
    printf("nob: the contract and the embedding example run against %s\n", out);
    return 0;
}

static int cmd_contract(const target_t *t);

static int cmd_test(const target_t *t) {
    char lib[512];
    static char hosted[8192];
    if (build_lib(t, lib, sizeof lib, hosted, sizeof hosted))
        return 1;
    if (!exists("tests/test_main.c")) {
        printf("nob: tests/ not present (public checkout); running the contract check of the examples instead\n");
        return cmd_contract(t);
    }
    char dir[256], objdir[300], exe[512];
    build_dir(dir, sizeof dir, t);
    snprintf(objdir, sizeof objdir, "%s/obj", dir);
    snprintf(exe, sizeof exe, "%s/pinax_tests%s", dir, t->exe);
    static char objs[8192];
    objs[0] = '\0';
    if (compile_set(t, own_flags(t), "", test_sources, COUNT(test_sources), objdir, objs, sizeof objs))
        return 1;
    // Objects first, then the archive, so that the hosted proven objects can pull from it.
    char cmd[20000];
    snprintf(cmd, sizeof cmd, "%s %s -o %s%s%s %s/libpinax_math.a %s %s", t->cc, t->sanitize ? "-fsanitize=address,undefined" : "",
             exe, objs, hosted, dir, lib, strcmp(t->exe, ".exe") == 0 ? "-static -lbcrypt" : "-lm -pthread");
    if (run(cmd))
        return 1;
    // the loop and its channels, with real threads: the host library as a host links it
    char loop_exe[512];
    snprintf(loop_exe, sizeof loop_exe, "%s/pinax_loop_tests%s", dir, t->exe);
    objs[0] = '\0';
    if (compile_set(t, own_flags(t), "", loop_test_sources, COUNT(loop_test_sources), objdir, objs, sizeof objs))
        return 1;
    snprintf(cmd, sizeof cmd, "%s %s -o %s%s %s/libpinax_host.a %s %s", t->cc,
             t->sanitize ? "-fsanitize=address,undefined" : "", loop_exe, objs, dir, lib,
             strcmp(t->exe, ".exe") == 0 ? "-static -lbcrypt" : "-lm -pthread");
    if (run(cmd))
        return 1;
    if (strcmp(t->name, "native") != 0) {
        printf("nob: built %s and %s (cross target; run them on the target)\n", exe, loop_exe);
        return 0;
    }
    snprintf(cmd, sizeof cmd, "./%s && ./%s", exe, loop_exe);
    if (run(cmd))
        return 1;
    // RFC-0043: a host that does not register sqlite does not link it (the archive members stay out)
    snprintf(cmd, sizeof cmd, "! nm %s | grep -q ' sqlite3_'", loop_exe);
    if (run(cmd))
        return 1;
    if (exists("tests/embed/host_min.c")) { // the embedding example: the public header and the library, nothing else
        snprintf(cmd, sizeof cmd,
                 "%s -std=c99 -Wall -Wextra -Werror %s -Iinclude tests/embed/host_min.c %s -lm -o %s/host_min && "
                 "test \"$(./%s/host_min)\" = 42",
                 t->cc, t->sanitize ? "-fsanitize=address,undefined" : "", lib, dir, dir);
        if (run(cmd))
            return 1;
    }
    if (exists("tests/pnx/run.sh")) { // the command and the host modules, through real files
        snprintf(cmd, sizeof cmd, "sh tests/pnx/run.sh %s/pnx", dir);
        if (run(cmd))
            return 1;
    }
    printf("nob: tests passed\n");
    return 0;
}

// ---- the one-file distribution (RFC-0015 E7) ----------------------------------------------
//
// ./nob dist writes build/dist/pinax.h (the header as it is) and build/dist/pinax.c: the core
// and the parts of the vendored proven_c_lib it calls, as one translation unit. A host adds
// those two files to its build and nothing else.

// What the core links from proven_c_lib (hosted build).
static const char *const dist_proven[] = {
    "vendor/proven/platform/proven_sys_mem.c", "vendor/proven/src/proven/buffer.c",
    "vendor/proven/src/proven/encode.c",        "vendor/proven/src/proven/url.c",
    "vendor/proven/src/proven/float_decimal.c", "vendor/proven/src/proven/float_format.c",
    "vendor/proven/src/proven/float_parse.c",   "vendor/proven/src/proven/fmt.c",
    "vendor/proven/src/proven/hash.c",          "vendor/proven/src/proven/scan.c",
    "vendor/proven/src/proven/u16str.c",        "vendor/proven/src/proven/u8str.c",
    "vendor/proven/src/proven/utf.c",           "vendor/proven/platform/proven_sys_crc.c",
    // proven_math's float_ops: f.sqrt to f.max (D0121); the module math is pinax_math.c, beside this file
    "vendor/proven/math/src/float_ops.c",
};
// Static names several of those files define: in one translation unit each file listed here
// sees its own under another name.
static const struct {
    const char *file, *name;
} dist_renames[] = {{"vendor/proven/src/proven/encode.c", "hex_value"}, {"vendor/proven/src/proven/url.c", "hex_value"},
                    {"vendor/proven/src/proven/float_decimal.c", "proven_float_from_bits"}};

static const char *const dist_dirs[] = {"include/", "src/", "vendor/proven/include/", "vendor/proven/platform/",
                                        "vendor/proven/src/proven/", "vendor/proven/src/", "vendor/proven/math/include/",
                                        "vendor/proven/math/src/", "vendor/proven/math/src/cm/"};

static char   dist_seen[256][200];
static size_t dist_seen_n;

static bool dist_visit(const char *path) {
    for (size_t k = 0; k < dist_seen_n; ++k) {
        if (strcmp(dist_seen[k], path) == 0)
            return false;
    }
    if (dist_seen_n == COUNT(dist_seen))
        return false;
    snprintf(dist_seen[dist_seen_n++], sizeof dist_seen[0], "%s", path);
    return true;
}

// Copies `path` to `out`, putting each file it includes with quotes in its place, once.
// A file included more than once on purpose (the interpreter's body, once for pnx_execute and once
// for pnx_step): put in every time, not only the first.
static const char *const dist_repeat[] = {"src/pinax_exec.h"};
static bool dist_repeats(const char *path) {
    for (size_t k = 0; k < COUNT(dist_repeat); ++k)
        if (strcmp(path, dist_repeat[k]) == 0)
            return true;
    return false;
}

static int dist_emit(FILE *out, const char *path) {
    FILE *in = fopen(path, "r");
    if (!in) {
        fprintf(stderr, "nob: cannot read %s\n", path);
        return 1;
    }
    char dir[200] = "";
    const char *slash = strrchr(path, '/');
    if (slash)
        snprintf(dir, sizeof dir, "%.*s", (int)(slash - path + 1), path);
    fprintf(out, "\n/* ---- %s ---- */\n", path);
    char line[4096];
    int  status = 0;
    while (!status && fgets(line, sizeof line, in)) {
        const char *p = line;
        while (*p == ' ' || *p == '\t')
            ++p;
        char name[160];
        if (*p == '#' && sscanf(p + 1, " include \"%159[^\"]\"", name) == 1) {
            if (strcmp(name, "pinax.h") == 0) { // the public header stays a file of its own
                if (dist_visit("include/pinax.h"))
                    fputs("#include \"pinax.h\"\n", out);
                continue;
            }
            char found[400] = "";
            snprintf(found, sizeof found, "%s%s", dir, name);
            for (size_t k = 0; !exists(found) && k < COUNT(dist_dirs); ++k)
                snprintf(found, sizeof found, "%s%s", dist_dirs[k], name);
            if (exists(found)) {
                if (dist_repeats(found) || dist_visit(found))
                    status = dist_emit(out, found);
                continue;
            }
        }
        fputs(line, out);
    }
    fclose(in);
    return status;
}

// pinax_math.c (D0121): the module math as one file beside pinax.c, by proven_math's integer path (CORE-MATH's files
// do not share one translation unit). It calls proven's float_ops in pinax.c under pinax.c's prefix, and its own
// names get the prefix too: only pinax_host_register_math stays global. A host compiles it with pinax.c and calls
// that function, or leaves it out.
static int dist_math(const target_t *t) {
    FILE *out = fopen("build/dist/pinax_math.c", "w");
    if (!out)
        return 1;
    fputs("/*\n * pinax_math.c - the Pinax module math (exp, log, pow, sin, cos, tan, atan2, and more) as one file, beside\n"
          " * pinax.c: cc -std=c23 -c pinax_math.c, then call pinax_host_register_math(state) (and _math_more). By\n"
          " * `./nob dist`; do not edit. proven_math's integer path: correctly rounded, the same bits as the fast\n"
          " * archive libpinax_math.a, slower. Under the MIT license, as pinax.c (proven_c_lib's notice is there).\n */\n"
          "#define PROVEN_FLOAT_MATH_SMALL 1\n",
          out);
    FILE *prefix = fopen("build/dist/prefix.h", "r");
    char  line[512];
    if (!prefix) {
        fclose(out);
        return 1;
    }
    while (fgets(line, sizeof line, prefix)) // the names of pinax.c it calls
        fputs(line, out);
    fclose(prefix);
    fputs("#if defined(__GNUC__)\n#pragma GCC diagnostic ignored \"-Wunused-const-variable\"\n"
          "#pragma GCC diagnostic ignored \"-Wunused-function\"\n#endif\n",
          out);
    dist_seen_n = 0;
    int status = dist_emit(out, "vendor/proven/math/src/float_math.c");
    if (!status)
        status = dist_emit(out, math_module);
    if (!status)
        status = dist_emit(out, math_more_module);
    if (fclose(out) || status)
        return 1;
    char cmd[3000];
    snprintf(cmd, sizeof cmd,
             "%s -std=c23 -O2 -Wall -Wextra -Werror -Ibuild/dist -c build/dist/pinax_math.c -o build/dist/pinax_math.o && "
             "nm -g --defined-only build/dist/pinax_math.o | awk 'NF==3 && $3 !~ /^pinax_/ {print \"#define \"$3\" pinax__math_\"$3}' "
             "| sort -u > build/dist/prefix_math.h && "
             "{ head -n 7 build/dist/pinax_math.c; cat build/dist/prefix_math.h; tail -n +8 build/dist/pinax_math.c; } > "
             "build/dist/pinax_math.c.new && mv build/dist/pinax_math.c.new build/dist/pinax_math.c && "
             "%s -std=c23 -O2 -Wall -Wextra -Werror -Ibuild/dist -c build/dist/pinax_math.c -o build/dist/pinax_math.o && "
             "test -z \"$(nm -g --defined-only build/dist/pinax_math.o | awk 'NF==3 && $3 !~ /^pinax_/')\"",
             t->cc, t->cc);
    if (run(cmd))
        return 1;
    // it links with pinax.o and gives what the archives give: e to the power atan2(1, 1), the bits of the fast path
    FILE *c = fopen("build/dist/math_min.c", "w");
    if (!c)
        return 1;
    fputs("#include <stdio.h>\n#include <string.h>\n#include \"pinax.h\"\n"
          "pinax_err pinax_host_register_math(pinax_state *state);\n"
          "static unsigned char block[1 << 20];\n"
          "int main(void) {\n"
          "    pinax_config config = {.struct_size = sizeof config};\n"
          "    pinax_state *s;\n"
          "    const char *src = \"use math .\\ndef g gives r float do 1e0 math.exp 1e0 1e0 math.atan2 math.pow end\\n\";\n"
          "    pinax_word w;\n"
          "    int64_t r = 0;\n"
          "    if (pinax_open((pinax_mem){block, sizeof block}, &config, &s) || pinax_host_register_math(s) ||\n"
          "        pinax_load(s, \"m\", (pinax_str){(const unsigned char *)src, strlen(src)}, PINAX_LOAD_CODE) ||\n"
          "        pinax_find(s, \"g\", \"(gives r float)\", 0, &w) || pinax_run(s, w, &(pinax_args){.ri = &r}))\n"
          "        return 1;\n"
          "    printf(\"%llx\\n\", (unsigned long long)r);\n"
          "    return 0;\n"
          "}\n",
          c);
    if (fclose(c))
        return 1;
    snprintf(cmd, sizeof cmd,
             "%s -std=c23 -Wall -Wextra -Werror -Ibuild/dist build/dist/math_min.c build/dist/pinax_math.o build/dist/pinax.o -lm "
             "-o build/dist/math_min && test \"$(./build/dist/math_min)\" = 40018bd669471caa",
             t->cc);
    return run(cmd);
}

// pinax_more.c (RFC-0060): the modules date, utf8, rng, txt and calls as one file beside pinax.c, whose proven it calls under
// pinax.c's prefix. Only the five registrations are global. fs needs the operating system and is in libpinax_more.a.
static int dist_more(const target_t *t) {
    FILE *out = fopen("build/dist/pinax_more.c", "w");
    if (!out)
        return 1;
    fputs("/*\n * pinax_more.c - the Pinax modules date, utf8, rng, txt and calls as one file, beside pinax.c:\n"
          " * cc -std=c23 -c pinax_more.c, then call pinax_host_register_date(state) and the like. Generated by\n"
          " * `./nob dist`; do not edit. Under the MIT license, as pinax.c (proven_c_lib's notice is there).\n */\n",
          out);
    FILE *prefix = fopen("build/dist/prefix.h", "r");
    char  line[512], cmd[3000];
    if (!prefix) {
        fclose(out);
        return 1;
    }
    while (fgets(line, sizeof line, prefix))
        fputs(line, out);
    fclose(prefix);
    fputs("#if defined(__GNUC__)\n#pragma GCC diagnostic ignored \"-Wunused-const-variable\"\n"
          "#pragma GCC diagnostic ignored \"-Wunused-function\"\n#endif\n",
          out);
    dist_seen_n = 0;
    const int status = dist_emit(out, more_modules[0]);
    if (fclose(out) || status)
        return 1;
    FILE *c = fopen("build/dist/more_min.c", "w");
    if (!c)
        return 1;
    fputs("#include <stdio.h>\n#include <string.h>\n#include \"pinax.h\"\n"
          "pinax_err pinax_host_register_date(pinax_state *), pinax_host_register_utf8(pinax_state *);\n"
          "pinax_err pinax_host_register_rng(pinax_state *), pinax_host_register_txt(pinax_state *);\n"
          "static unsigned char block[1 << 20];\n"
          "int main(void) {\n"
          "    pinax_config config = {.struct_size = sizeof config};\n"
          "    pinax_state *s;\n"
          "    const char *src = \"use date .\\nuse utf8 .\\nuse rng .\\nuse txt .\\ndef g gives r str or fail do\\n\"\n"
          "        \"0 540 date.rfc3339 or_fail 1 rng.next drop drop 0xac00 utf8.encode or_fail txt.reverse drop end\\n\";\n"
          "    pinax_word w;\n"
          "    pinax_str r = {0};\n"
          "    if (pinax_open((pinax_mem){block, sizeof block}, &config, &s) || pinax_host_register_date(s) ||\n"
          "        pinax_host_register_utf8(s) || pinax_host_register_rng(s) || pinax_host_register_txt(s) ||\n"
          "        pinax_load(s, \"m\", (pinax_str){(const unsigned char *)src, strlen(src)}, PINAX_LOAD_CODE) ||\n"
          "        pinax_find(s, \"g\", \"(gives r str or fail)\", 0, &w) || pinax_run(s, w, &(pinax_args){.rs = &r}))\n"
          "        return 1;\n"
          "    printf(\"%.*s\\n\", (int)r.len, (const char *)r.ptr);\n"
          "    return 0;\n"
          "}\n",
          c);
    if (fclose(c))
        return 1;
    snprintf(cmd, sizeof cmd,
             "%s -std=c23 -O2 -Wall -Wextra -Werror -Ibuild/dist -c build/dist/pinax_more.c -o build/dist/pinax_more.o && "
             "test -z \"$(nm -g --defined-only build/dist/pinax_more.o | awk 'NF==3 && $3 !~ /^pinax_host_register_/')\" && "
             "%s -std=c23 -Wall -Wextra -Werror -Ibuild/dist build/dist/more_min.c build/dist/pinax_more.o build/dist/pinax.o -lm "
             "-o build/dist/more_min && test \"$(./build/dist/more_min)\" = 1970-01-01T09:00:00.000+09:00",
             t->cc, t->cc);
    return run(cmd);
}

static int cmd_dist(const target_t *t) {
    if (mkdirs("build/dist"))
        return 1;
    if (run("cp include/pinax.h build/dist/pinax.h"))
        return 1;
    FILE *out = fopen("build/dist/pinax.c", "w");
    if (!out)
        return 1;
    fputs("/*\n * pinax.c - the Pinax scripting language as one file: the core and the parts of\n"
          " * proven_c_lib it uses. Generated by `./nob dist`; do not edit. Build it as C23 beside\n"
          " * pinax.h:   cc -std=c23 -c pinax.c\n"
          " * Both Pinax and proven_c_lib are under the MIT license; their notices follow.\n */\n",
          out);
    static const char *const notices[] = {"LICENSE", "vendor/proven/LICENSE"};
    for (size_t k = 0; k < COUNT(notices); ++k) {
        FILE *in = fopen(notices[k], "r");
        char  line[1024];
        if (!in) {
            fprintf(stderr, "nob: cannot read %s\n", notices[k]);
            fclose(out);
            return 1;
        }
        fprintf(out, "/*\n * %s\n *\n", k ? "proven_c_lib" : "Pinax");
        while (fgets(line, sizeof line, in))
            fprintf(out, " * %s", line);
        fputs(" */\n", out);
        fclose(in);
    }
    // a table of a proven header is used by one of its files only: here every file sees it
    fputs("#if defined(__GNUC__)\n#pragma GCC diagnostic ignored \"-Wunused-const-variable\"\n#endif\n", out);
    // the parts of the build first; proven's macros follow them, and as in proven_flags_of Pinax has no CRC-64
    dist_seen_n = 0;
    int status = dist_visit("src/pinax_config.h") ? dist_emit(out, "src/pinax_config.h") : 1;
    fputs("#if defined(PINAX_SMALL_FLOAT) && !defined(PROVEN_FLOAT_DECIMAL_SMALL)\n#define PROVEN_FLOAT_DECIMAL_SMALL 1\n#endif\n"
          "#if defined(PINAX_SMALL_CRC) && !defined(PROVEN_CRC32_SMALL)\n#define PROVEN_CRC32_SMALL 1\n#endif\n"
          "#ifndef PROVEN_CRC64_SMALL\n#define PROVEN_CRC64_SMALL 1\n#endif\n", out);
    for (size_t k = 0; !status && k < COUNT(dist_proven); ++k) {
        for (size_t j = 0; j < COUNT(dist_renames); ++j) {
            if (strcmp(dist_renames[j].file, dist_proven[k]) == 0)
                fprintf(out, "#pragma push_macro(\"%s\")\n#undef %s\n#define %s %s_%zu\n", dist_renames[j].name,
                        dist_renames[j].name, dist_renames[j].name, dist_renames[j].name, k);
        }
        status = dist_emit(out, dist_proven[k]);
        for (size_t j = 0; j < COUNT(dist_renames); ++j) {
            if (strcmp(dist_renames[j].file, dist_proven[k]) == 0)
                fprintf(out, "#undef %s\n#pragma pop_macro(\"%s\")\n", dist_renames[j].name, dist_renames[j].name);
        }
    }
    for (size_t k = 0; !status && k < core_count; ++k)
        status = dist_emit(out, core_sources[k]);
    if (fclose(out) || status)
        return 1;
    // it must build on its own, and the embedding example must run on it
    char cmd[2000];
    snprintf(cmd, sizeof cmd, "%s -std=c23 -O2 -Wall -Wextra -Werror -Ibuild/dist -c build/dist/pinax.c -o build/dist/pinax.o",
             t->cc);
    if (run(cmd))
        return 1;
    // Only the public names stay global (RFC-0058 C1): every other global of the file gets the reserved prefix,
    // pnx_x as pinax__x and proven_x as pinax__proven_x, by a block of defines put first, then it is built again.
    // pinax_native.h gets the same block for the names it calls.
    snprintf(cmd, sizeof cmd,
             "nm -g --defined-only build/dist/pinax.o | awk 'NF==3 && $3 ~ /^pnx_/ {print \"#define \"$3\" pinax__\"substr($3,5)} "
             "NF==3 && $3 ~ /^proven_/ {print \"#define \"$3\" pinax__\"$3}' | sort -u > build/dist/prefix.h && "
             "{ echo '/* Every name of this file that is not public gets the prefix pinax__ (RFC-0058 C1). */'; "
             "cat build/dist/prefix.h build/dist/pinax.c; } > build/dist/pinax.c.new && mv build/dist/pinax.c.new build/dist/pinax.c");
    if (run(cmd))
        return 1;
    snprintf(cmd, sizeof cmd, "%s -std=c23 -O2 -Wall -Wextra -Werror -Ibuild/dist -c build/dist/pinax.c -o build/dist/pinax.o && "
             "test -z \"$(nm -g --defined-only build/dist/pinax.o | awk 'NF==3 && $3 !~ /^pinax_/')\"",
             t->cc);
    if (run(cmd))
        return 1;
    if (exists("tests/embed/host_min.c")) {
        snprintf(cmd, sizeof cmd,
                 "%s -std=c99 -Wall -Wextra -Werror -Ibuild/dist tests/embed/host_min.c build/dist/pinax.o -lm "
                 "-o build/dist/host_min && test \"$(./build/dist/host_min)\" = 42",
                 t->cc);
        if (run(cmd))
            return 1;
    }
    // what exported code includes (RFC-0028): the instruction functions, as one header of this build
    // and as the run-only file (D0124): no warning, and the functions of pinax.h all there
    snprintf(cmd, sizeof cmd,
             "%s -std=c23 -Os -Wall -Wextra -Werror -DPINAX_NO_COMPILER -DPINAX_NO_NATIVE -Ibuild/dist -c build/dist/pinax.c "
             "-o build/dist/pinax_run.o && "
             "nm -g --defined-only build/dist/pinax.o | awk 'NF==3 && $3 ~ /^pinax_/ {print $3}' | grep -v '^pinax__' | sort > build/dist/all.names && "
             "nm -g --defined-only build/dist/pinax_run.o | awk 'NF==3 && $3 ~ /^pinax_/ {print $3}' | grep -v '^pinax__' | sort | "
             "cmp - build/dist/all.names && test -z \"$(nm -g --defined-only build/dist/pinax_run.o | awk 'NF==3 && $3 !~ /^pinax_/')\"",
             t->cc);
    if (run(cmd))
        return 1;
    snprintf(cmd, sizeof cmd, // the compiler alone left out: the bodies of exported code stay
             "%s -std=c23 -O1 -Wall -Wextra -Werror -DPINAX_NO_COMPILER -Ibuild/dist -c build/dist/pinax.c -o build/dist/pinax_run2.o", t->cc);
    if (run(cmd))
        return 1;
    for (int k = 0; k < 2; ++k) { // the small parts (D0125), whole and run-only
        snprintf(cmd, sizeof cmd,
                 "%s -std=c23 -O2 -Wall -Wextra -Werror -DPINAX_SMALL_FLOAT -DPINAX_SMALL_CRC%s -Ibuild/dist "
                 "-c build/dist/pinax.c -o build/dist/pinax_small%d.o", t->cc, k ? " -DPINAX_NO_COMPILER -DPINAX_NO_NATIVE" : "", k);
        if (run(cmd))
            return 1;
    }
    static const struct { const char *flags, *features; } editions[] = { // T133; every pair: tests/tools/editions_check.sh
        {"-DPINAX_EDITION_MIN", "0"}, {"-DPINAX_EDITION_MID", "1856"}, {"", "2047"},
        {"-DPINAX_EDITION_MIN -DPINAX_WITH_JSON -DPINAX_WITH_COMPILER", "66"}, {"-DPINAX_EDITION_MID -DPINAX_SMALL_FLOAT", "1600"}};
    for (size_t k = 0; exists("tests/embed/features.c") && k < COUNT(editions); ++k) {
        snprintf(cmd, sizeof cmd,
                 "%s -std=c23 -O2 -Wall -Wextra -Werror %s -Ibuild/dist -c build/dist/pinax.c -o build/dist/pinax_edition.o && "
                 "%s -std=c99 -Ibuild/dist tests/embed/features.c build/dist/pinax_edition.o -lm -o build/dist/features && "
                 "test \"$(build/dist/features)\" = %s", t->cc, editions[k].flags, t->cc, editions[k].features);
        if (run(cmd))
            return 1;
    }
    snprintf(cmd, sizeof cmd, "%s -std=c99 -Ibuild/dist tests/embed/host_min.c build/dist/pinax_small0.o -lm -o build/dist/host_small && "
             "test \"$(./build/dist/host_small)\" = 42", t->cc);
    if (exists("tests/embed/host_min.c") && run(cmd))
        return 1;
    FILE *native = fopen("build/dist/pinax_native.h", "w");
    if (!native)
        return 1;
    fputs("/*\n * pinax_native.h - what the C that `pnx export-c` writes includes: the instruction functions\n"
          " * of this build of pinax.c. Generated by `./nob dist`; do not edit. Code exported by another build\n"
          " * carries another hash and is not attached. Under the MIT license, as pinax.c.\n */\n"
          "#ifndef PINAX_NATIVE_H\n#define PINAX_NATIVE_H\n"
          "#if defined(__GNUC__)\n#pragma GCC diagnostic ignored \"-Wunused-const-variable\"\n"
          "#pragma GCC diagnostic ignored \"-Wunused-function\"\n#endif\n",
          native);
    { // the names of pinax.c it calls, under the prefix pinax.c gives them (RFC-0058 C1)
        FILE *prefix = fopen("build/dist/prefix.h", "r");
        char  line[512];
        if (!prefix) {
            fclose(native);
            return 1;
        }
        while (fgets(line, sizeof line, prefix))
            if (strncmp(line, "#define pnx_", 12) == 0)
                fputs(line, native);
        fclose(prefix);
    }
    dist_seen_n = 0;
    status = dist_emit(native, "src/pinax_ops.h");
    fputs("#endif\n", native);
    if (fclose(native) || status)
        return 1;
    snprintf(cmd, sizeof cmd,
             "printf '#include \"pinax_native.h\"\\nint pinax_native_check(void) { return PINAX_OK; }\\n' | "
             "%s -std=c23 -Wall -Wextra -Werror -Ibuild/dist -x c -c - -o build/dist/native_check.o",
             t->cc);
    if (run(cmd))
        return 1;
    if (run("! grep -qi sqlite build/dist/pinax.c")) // RFC-0043: the one-file core knows nothing of sqlite
        return 1;
    if (dist_math(t) || dist_more(t))
        return 1;
    printf("nob: wrote build/dist/pinax.h, build/dist/pinax.c, build/dist/pinax_native.h, build/dist/pinax_math.c and build/dist/pinax_more.c\n");
    return 0;
}

// The smaller archives, built for size (S3): -Os but for pinax_vm.c, whose loop keeps -O2, and hash.c (measured: -Os there costs
// the interpreter 14 percent, elsewhere nothing). Each with its release form in build/<target>/release/ (only pinax.h's
// names global, as libpinax.a).
//   libpinax_core.a  without the six optional standard modules (D0122) and the interpreter bodies of exported code
//                    (PINAX_NO_NATIVE, size diet S1)
//   libpinax_run.a   that, without the compiler (PINAX_NO_COMPILER, D0124): it runs bytecode and images
//                    with small float text and CRC (D0125): the minimum edition
//   libpinax_custom.a the edition and the parts asked for (D0127): min at -Os as these, mid and max at -O2
static int build_preset(const target_t *t, const char *name, unsigned parts, bool for_size, const char *says,
                        char *lib, size_t lib_cap) {
    char dir[256], cdir[300], objdir[400], flags[1300];
    static char cmd[60000], objs[16384];
    build_dir(dir, sizeof dir, t);
    snprintf(cdir, sizeof cdir, "%s/%s", dir, name);
    snprintf(objdir, sizeof objdir, "%s/obj", cdir);
    mkdirs(objdir);
    const char *small = t->debug || t->sanitize || !for_size ? "" : " -Os"; // after mode_flags' -O2: the last -O counts
    char fast[1200], pflags[800];
    snprintf(fast, sizeof fast, "-std=c23 -Wall -Wextra -pedantic -Werror %s -Iinclude -Isrc -Ivendor/proven/include "
             "-Ivendor/proven/math/include%s", mode_flags(t), part_flags(parts));
    snprintf(flags, sizeof flags, "%s%s", fast, small);
    snprintf(pflags, sizeof pflags, "%s%s", proven_flags_of(t, parts), small);
    objs[0] = '\0';
    for (size_t i = 0; i < core_count; ++i)
        if (compile_set(t, strcmp(core_sources[i], "src/pinax_vm.c") == 0 ? fast : flags, "", &core_sources[i], 1, objdir,
                        objs, sizeof objs))
            return 1;
    char phash[800]; // hash.c as fast as pinax_vm.c: the records of every map go through it (600 bytes; D0127)
    snprintf(phash, sizeof phash, "%s", proven_flags_of(t, parts));
    for (size_t i = 0; i < COUNT(proven_portable); ++i)
        if (compile_set(t, strcmp(proven_portable[i], "src/proven/hash.c") == 0 ? phash : pflags, "vendor/proven/", &proven_portable[i],
                        1, objdir, objs, sizeof objs))
            return 1;
    if (compile_set(t, pflags, "vendor/proven/", proven_lib_hosted, COUNT(proven_lib_hosted), objdir, objs, sizeof objs))
        return 1;
    snprintf(lib, lib_cap, "%s/libpinax_%s.a", cdir, name);
    snprintf(cmd, sizeof cmd, "rm -f %s && %s rcs %s%s", lib, t->ar, lib, objs);
    if (run(cmd))
        return 1;
    char objcopy[256], probe[600], rel[400], roots[500], out[500];
    tool_of(t, "objcopy", objcopy, sizeof objcopy);
    snprintf(probe, sizeof probe, "%s --version >/dev/null 2>&1", objcopy);
    if (system(probe) != 0)
        return 0;
    // the release form: what the names of pinax.h reach (no exported code calls the core's own names here); those
    // of them that stay global are renamed pinax__
    snprintf(rel, sizeof rel, "%s/release", dir);
    mkdirs(rel);
    snprintf(roots, sizeof roots, "%s/release-work", dir);
    mkdirs(roots);
    snprintf(roots, sizeof roots, "%s/libpinax_%s.roots", cdir, name);
    FILE *f = fopen(roots, "w");
    if (!f || public_names("include/pinax.h", "PINAX_API", f, NULL))
        return 1;
    fclose(f);
    if (parts & PART_NATIVE) { // exported code calls the core's own names (as in libpinax.a)
        char nm[256];
        tool_of(t, "nm", nm, sizeof nm);
        snprintf(cmd, sizeof cmd, "%s -g --defined-only %s | awk 'NF==3 && $3 ~ /^pnx_/ {print $3}' | sort -u >> %s", nm, lib, roots);
        if (run(cmd))
            return 1;
    }
    snprintf(out, sizeof out, "%s/libpinax_%s.a", rel, name);
    if (localize(t, lib, roots, true, out))
        return 1;
    char opts[700], linkdir[500];
    snprintf(linkdir, sizeof linkdir, "%s/release-work", dir);
    snprintf(opts, sizeof opts, "-Wl,@%s/libpinax_%s.a.need", linkdir, name);
    snprintf(roots, sizeof roots, "link_%s", name);
    if (link_check(t, linkdir, roots, opts, out))
        return 1;
    printf("nob: built %s (%s; %s)\n", out, says, for_size ? "-Os, the interpreter and the hashes -O2" : "-O2");
    return 0;
}

// Both, and on the native target their tests: tests/embed/left_out.c (a program of the full library writes the
// bytecode of a json program, and the core refuses `use` of each left-out module and that bytecode, naming them, and
// runs a program of the rest) and tests/embed/run_only.c.
static int cmd_core(const target_t *t) {
    char dir[256], lib[512], run_lib[512], full[512], cmd[20000];
    build_dir(dir, sizeof dir, t);
    if (build_preset(t, "core", EDITION_MID, true, "none of rex json csv sheet toml md, no exported code", lib, sizeof lib) ||
        build_preset(t, "run", EDITION_MIN, true,
                     "the core without the compiler", run_lib, sizeof run_lib))
        return 1;
    if (strcmp(t->exe, ".exe") == 0 || !exists("tests/embed/left_out.c"))
        return 0;
    snprintf(full, sizeof full, "%s/libpinax.a", dir);
    if (!exists(full)) {
        fprintf(stderr, "nob: core: build the full library first (./nob build)\n");
        return 1;
    }
    const char *flags = "-std=c23 -Wall -Wextra -Werror -Iinclude -Isrc";
    snprintf(cmd, sizeof cmd,
             "%s %s %s -DLEFT_OUT_MAKE tests/embed/left_out.c %s -lm -pthread -o %s/core/left_out_make && "
             "%s %s %s tests/embed/left_out.c %s -lm -pthread -o %s/core/left_out && "
             "./%s/core/left_out_make %s/core/left_out.bc && ./%s/core/left_out %s/core/left_out.bc",
             t->cc, flags, mode_flags(t), full, dir, t->cc, flags, mode_flags(t), lib, dir, dir, dir, dir, dir);
    if (run(cmd))
        return 1;
    snprintf(cmd, sizeof cmd,
             "%s %s %s -DRUN_ONLY_MAKE tests/embed/run_only.c %s -lm -pthread -o %s/run/run_make && "
             "%s %s %s -DRUN_ONLY_BACK tests/embed/run_only.c %s -lm -pthread -o %s/run/run_back && "
             "%s %s %s tests/embed/run_only.c %s -lm -pthread -o %s/run/run_only && "
             "./%s/run/run_make %s/run && ./%s/run/run_only %s/run && ./%s/run/run_back %s/run",
             t->cc, flags, mode_flags(t), lib, dir, t->cc, flags, mode_flags(t), lib, dir, t->cc, flags, mode_flags(t),
             run_lib, dir, dir, dir, dir, dir, dir, dir);
    if (run(cmd))
        return 1;
    // T131: the same text of floats and the same CRCs from the core (fast) and the run-only library (small), and by
    // default the one really has the tables and the other not.
    snprintf(cmd, sizeof cmd,
             "for k in core run; do %s %s %s -Ivendor/proven/include -Ivendor/proven/math/include tests/embed/small_tables.c "
             "%s/$k/libpinax_$k.a -lm -pthread -o %s/$k/small_tables && ./%s/$k/small_tables > %s/$k/small_tables.out || exit 1; "
             "done; cmp %s/core/small_tables.out %s/run/small_tables.out", t->cc, flags, mode_flags(t), dir, dir, dir, dir, dir, dir);
    if (run(cmd))
        return 1;
    printf("small_tables: the same text of floats and the same hashes from the core and the run-only library\n");
    if (!t->sanitize && !t->debug) {
        // T132: the release archives as given: the run-only test runs on them, and names nothing reaches are not there
        snprintf(cmd, sizeof cmd,
                 "r=%s/release; test -f $r/libpinax_core.a || exit 0; "
                 "%s %s -DRUN_ONLY_MAKE tests/embed/run_only.c $r/libpinax_core.a -lm -pthread -o %s/run/rel_make && "
                 "%s %s -DRUN_ONLY_BACK tests/embed/run_only.c $r/libpinax_core.a -lm -pthread -o %s/run/rel_back && "
                 "%s %s tests/embed/run_only.c $r/libpinax_run.a -lm -pthread -o %s/run/rel_only && "
                 "mkdir -p %s/run/rel && ./%s/run/rel_make %s/run/rel && ./%s/run/rel_only %s/run/rel && ./%s/run/rel_back %s/run/rel || exit 1; "
                 "for a in libpinax libpinax_core libpinax_run libpinax_host; do "
                 "for s in proven_crc64_update proven_base64_decoded_size proven_float32_add; do "
                 "! nm $r/$a.a | grep -q \" $s\" || { echo \"nob: core: $a.a holds $s\" >&2; exit 1; }; done; done; "
                 "for a in libpinax_core libpinax_run; do ! nm $r/$a.a | grep -q ' pinax__export_c' || exit 1; done",
                 dir, t->cc, flags, dir, t->cc, flags, dir, t->cc, flags, dir, dir, dir, dir, dir, dir, dir, dir);
        if (run(cmd))
            goto wrong;
        // T133: what each says it holds
        snprintf(cmd, sizeof cmd,
                 "r=%s/release; test -f $r/libpinax_core.a || exit 0; for p in '_core 1856' '_run 0'; do set -- $p; "
                 "%s -std=c99 -Wall -Wextra -Iinclude tests/embed/features.c $r/libpinax$1.a -lm -o %s/run/features && "
                 "test \"$(%s/run/features)\" = $2 || exit 1; done", dir, t->cc, dir, dir);
        if (run(cmd)) {
        wrong:
            fprintf(stderr, "nob: core: a release archive is not as it should be (T132, T133)\n");
            return 1;
        }
    }
    snprintf(cmd, sizeof cmd,
             "for s in proven_float_el_pow5_128 proven_float_grisu_powers CRC32_SLICE; do nm %s/core/libpinax_core.a | grep -q \" $s\" && "
             "! nm %s/run/libpinax_run.a | grep -q \" $s\" || { echo \"nob: core: $s\" >&2; exit 1; }; done", dir, dir);
    return run(cmd);
}

// ./nob core --edition=E: the library of that edition and those parts, build/<target>/release/libpinax_custom.a.
static int cmd_custom(const target_t *t, unsigned parts, bool for_size) {
    char lib[512], says[300] = "";
    for (size_t k = 0; k < COUNT(part_names); ++k)
        if (parts & 1u << k)
            snprintf(says + strlen(says), sizeof says - strlen(says), "%s%s", *says ? " " : "", part_names[k]);
    return build_preset(t, "custom", parts, for_size, *says ? says : "no optional part", lib, sizeof lib);
}

static int cmd_freestanding(void) {
    const char *objdir = "build/freestanding/obj";
    mkdirs(objdir);
    target_t t = {.name = "freestanding", .cc = getenv("CC") ? getenv("CC") : "cc"};
    const char *fs = "-ffreestanding -DPROVEN_FREESTANDING -DPROVEN_FMT_NO_FLOAT -DPROVEN_NO_U16STR";
    char own[1024], prov[1024];
    snprintf(own, sizeof own, "-std=c23 -Wall -Wextra -pedantic -Werror -O2 %s -Iinclude -Isrc -Ivendor/proven/include -Ivendor/proven/math/include", fs);
    snprintf(prov, sizeof prov, "-std=c23 -Wall -Wextra -Werror -O2 %s -Ivendor/proven/include -Ivendor/proven/math/include -Ivendor/proven/platform",
             fs);
    static char objs[16384];
    objs[0] = '\0';
    if (compile_set(&t, own, "", core_sources, core_count, objdir, objs, sizeof objs) ||
        compile_set(&t, prov, "vendor/proven/", proven_portable, COUNT(proven_portable), objdir, objs, sizeof objs))
        return 1;
    printf("nob: freestanding compile ok (%zu core + %zu proven files)\n", core_count, COUNT(proven_portable));
    return 0;
}

// The whole file at `path`, 0-terminated, in memory the caller frees; NULL when it cannot be read.
static char *slurp(const char *path, size_t *length) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    char  *text = NULL;
    size_t n = 0, cap = 0;
    for (size_t got;;) {
        if (n + 65536 + 1 > cap) {
            char *bigger = realloc(text, cap = (n + 65536 + 1) * 2);
            if (!bigger) {
                free(text);
                fclose(f);
                return NULL;
            }
            text = bigger;
        }
        if ((got = fread(text + n, 1, 65536, f)) == 0)
            break;
        n += got;
    }
    fclose(f);
    text[n] = '\0';
    *length = n;
    return text;
}

// A JavaScript module's text with each line's leading `export ` taken off, so that it can stand
// inside a page's script (the page and the module become one script).
static void put_module(FILE *out, const char *text) {
    for (const char *line = text; *line;) {
        const char *end = strchr(line, '\n');
        end = end ? end + 1 : line + strlen(line);
        if (strncmp(line, "export ", 7) == 0)
            line += 7;
        fwrite(line, 1, (size_t)(end - line), out);
        line = end;
    }
}

// The version of include/pinax.h ("0.34.5") and the date of the newest release heading of CHANGELOG.md ("2026-11-19"), for the
// start message of the playground. Each is "?" when it cannot be read.
static void release_facts(char *version, size_t vn, char *date, size_t dn) {
    snprintf(version, vn, "?");
    snprintf(date, dn, "?");
    size_t n;
    char  *h = slurp("include/pinax.h", &n);
    if (h) {
        const char *k[3] = {"PINAX_VERSION_MAJOR", "PINAX_VERSION_MINOR", "PINAX_VERSION_PATCH"};
        int         v[3] = {-1, -1, -1};
        for (int i = 0; i < 3; ++i) {
            const char *at = strstr(h, k[i]);
            if (at)
                v[i] = atoi(at + strlen(k[i]));
        }
        if (v[0] >= 0 && v[1] >= 0 && v[2] >= 0)
            snprintf(version, vn, "%d.%d.%d", v[0], v[1], v[2]);
        free(h);
    }
    char *c = slurp("CHANGELOG.md", &n);
    if (c) {
        // the first heading with a date ("## [0.36.0] - 2026-11-25"), with or without an `## [Unreleased]` above it
        for (const char *r = strstr(c, "\n## ["); r; r = strstr(r + 1, "\n## [")) {
            const char *eol = strchr(r + 1, '\n'), *close = strstr(r + 1, "] - ");
            if (close && (!eol || close < eol) && strlen(close) >= 14) {
                snprintf(date, dn, "%.10s", close + 4);
                break;
            }
        }
        free(c);
    }
}

// `page` with every `from` replaced by `to`, in memory the caller frees.
static char *replace_all(const char *page, size_t *n, const char *from, const char *to) {
    size_t count = 0, fl = strlen(from), tl = strlen(to);
    for (const char *p = page; (p = strstr(p, from)); p += fl)
        ++count;
    char *out = malloc(*n + count * (tl > fl ? tl - fl : 0) + 1), *w = out;
    if (!out)
        return NULL;
    const char *p = page, *q;
    while ((q = strstr(p, from))) {
        memcpy(w, p, (size_t)(q - p));
        w += q - p;
        memcpy(w, to, tl);
        w += tl;
        p = q + fl;
    }
    size_t rest = strlen(p);
    memcpy(w, p, rest + 1);
    *n = (size_t)(w - out) + rest;
    return out;
}

// build/dist/pinax-playground.html: src/wasm/playground.html with, at its marker lines, pinax.wasm
// in base64 (@PINAX_WASM_BASE64@), pinax.mjs (// @PINAX_MJS@) and console.mjs (// @PINAX_CONSOLE@),
// in that order. One file that runs Pinax opened from disk, with no server (the page cannot fetch
// beside itself there).
static int write_playground(void) {
    size_t page_n, mjs_n, con_n, words_n, comp_n, wasm_n;
    char  *page = slurp("src/wasm/playground.html", &page_n);
    if (page) { // the start message names the version and the day of its release
        char version[32], date[32];
        release_facts(version, sizeof version, date, sizeof date);
        char *a1 = replace_all(page, &page_n, "@PINAX_VERSION@", version);
        char *a2 = a1 ? replace_all(a1, &page_n, "@PINAX_DATE@", date) : NULL;
        free(page), free(a1);
        page = a2;
    }
    char  *mjs = slurp("src/wasm/pinax.mjs", &mjs_n);
    char  *con = slurp("src/wasm/console.mjs", &con_n);
    char  *words = slurp("src/wasm/words.mjs", &words_n);
    char  *comp = slurp("src/wasm/complete.mjs", &comp_n);
    char  *wasm = slurp("build/wasm/pinax.wasm", &wasm_n);
    FILE  *out = NULL;
    int    bad = 1;
    static const char *const marks[] = {"@PINAX_WASM_BASE64@\n", "// @PINAX_MJS@\n", "// @PINAX_CONSOLE@\n"};
    char *at[3] = {NULL, NULL, NULL};
    for (int k = 0; k < 3 && page; ++k)
        at[k] = strstr(k ? at[k - 1] : page, marks[k]);
    if (!at[2] || !mjs || !con || !words || !comp || !wasm || strstr(mjs, "</script") || strstr(con, "</script") || strstr(words, "</script") || strstr(comp, "</script") ||
        mkdirs("build/dist") || !(out = fopen("build/dist/pinax-playground.html", "wb"))) {
        fprintf(stderr, "nob: cannot write build/dist/pinax-playground.html\n");
        goto done;
    }
    const char *from = page;
    for (int k = 0; k < 3; ++k) {
        fwrite(from, 1, (size_t)(at[k] - from), out);
        from = at[k] + strlen(marks[k]);
        if (k == 1)
            put_module(out, mjs);
        else if (k == 2) { // the words and the completion come before the terminal that the page builds on
            put_module(out, words);
            put_module(out, comp);
            put_module(out, con);
        }
        else {
            static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            const unsigned char *b = (const unsigned char *)wasm;
            for (size_t i = 0; i < wasm_n; i += 3) {
                const uint32_t v = (uint32_t)b[i] << 16 | (i + 1 < wasm_n ? (uint32_t)b[i + 1] << 8 : 0) |
                                   (i + 2 < wasm_n ? b[i + 2] : 0);
                fputc(digits[v >> 18 & 63], out);
                fputc(digits[v >> 12 & 63], out);
                fputc(i + 1 < wasm_n ? digits[v >> 6 & 63] : '=', out);
                fputc(i + 2 < wasm_n ? digits[v & 63] : '=', out);
                if ((i / 3 + 1) % 19 == 0) // lines of 76
                    fputc('\n', out);
            }
            fputc('\n', out);
        }
    }
    fwrite(from, 1, page_n - (size_t)(from - page), out);
    bad = ferror(out);
done:
    if (out && fclose(out))
        bad = 1;
    free(page), free(mjs), free(con), free(wasm);
    return bad;
}

// The three promises a host relies on (a block too small, a budget and its resume, a registered C function), as
// docs/spec/examples/19-contract.c states them: built against the library of this target and run, so that an
// adopter can check them with their own compiler and platform with one command: ./nob contract
static int cmd_contract(const target_t *t) {
    char lib[512];
    static char hosted[8192];
    if (build_lib(t, lib, sizeof lib, hosted, sizeof hosted))
        return 1;
    if (!exists("docs/spec/examples/19-contract.c")) {
        fprintf(stderr, "nob: docs/spec/examples/19-contract.c is missing\n");
        return 1;
    }
    char dir[256], exe[512], cmd[4096];
    build_dir(dir, sizeof dir, t);
    snprintf(exe, sizeof exe, "%s/contract%s", dir, t->exe);
    if (!t->sanitize) { // the promises hold for what a release gives a host: the core's archive alone (RFC-0058 C1)
        snprintf(lib, sizeof lib, "%s/release/libpinax.a", dir);
        hosted[0] = '\0';
    }
    snprintf(cmd, sizeof cmd, "%s -std=c23 -Wall -Wextra -Werror -Iinclude %s docs/spec/examples/19-contract.c%s %s %s -o %s", t->cc,
             t->sanitize ? "-fsanitize=address,undefined" : "", hosted, lib,
             strcmp(t->exe, ".exe") == 0 ? "-static -lbcrypt" : "-lm -pthread", exe);
    if (run(cmd))
        return 1;
    if (strcmp(t->name, "native") != 0) {
        printf("nob: built %s (cross target; run it on the target)\n", exe);
        return 0;
    }
    snprintf(cmd, sizeof cmd, "./%s", exe);
    return run(cmd);
}

// The freestanding part as a WebAssembly module, with the glue of src/wasm/: no C library, the
// module io printing through an import, exports that src/wasm/pinax.mjs drives (P3).
static int cmd_wasm(void) {
    const char *objdir = "build/wasm/obj";
    mkdirs(objdir);
    static char cc[512];
    snprintf(cc, sizeof cc, "%s --target=wasm32 -nostdlib", getenv("PINAX_WASM_CC") ? getenv("PINAX_WASM_CC") : "clang");
    target_t t = {.name = "wasm", .cc = cc};
    const char *fs = "-ffreestanding -DPROVEN_FREESTANDING -DPROVEN_FMT_NO_FLOAT -DPROVEN_NO_U16STR";
    char own[1024], prov[1024];
    snprintf(own, sizeof own, "-std=c23 -Wall -Wextra -pedantic -Werror -O2 %s -Iinclude -Isrc -Ivendor/proven/include -Ivendor/proven/math/include", fs);
    snprintf(prov, sizeof prov, "-std=c23 -Wall -Wextra -Werror -O2 %s -Ivendor/proven/include -Ivendor/proven/math/include -Ivendor/proven/platform",
             fs);
    static const char *const glue[] = {"src/wasm/pinax_wasm.c"};
    char small_prov[1200];
    snprintf(small_prov, sizeof small_prov, "%s -DPROVEN_FLOAT_MATH_SMALL=1", prov);
    static char objs[16384];
    objs[0] = '\0';
    if (compile_set(&t, own, "", core_sources, core_count, objdir, objs, sizeof objs) ||
        compile_set(&t, prov, "vendor/proven/", proven_portable, COUNT(proven_portable), objdir, objs, sizeof objs) ||
        compile_set(&t, own, "", glue, COUNT(glue), objdir, objs, sizeof objs) ||
        compile_set(&t, own, "", &math_module, 1, objdir, objs, sizeof objs) || // math, small (D0121)
        compile_set(&t, own, "", &math_more_module, 1, objdir, objs, sizeof objs) ||
        compile_set(&t, own, "", more_modules, 1, objdir, objs, sizeof objs) || // the pure ones (RFC-0060)
        compile_set(&t, small_prov, "vendor/proven/", proven_math_small, COUNT(proven_math_small), objdir, objs, sizeof objs))
        return 1;
    // a stack of 1 MB: the compiler recurses into nested blocks
    static char cmd[20000];
    snprintf(cmd, sizeof cmd,
             "%s -Wl,--no-entry -Wl,-z,stack-size=1048576 -Wl,--strip-all -o build/wasm/pinax.wasm%s && "
             "cp src/wasm/pinax.mjs build/wasm/pinax.mjs",
             cc, objs);
    if (run(cmd))
        return 1;
    if (write_playground())
        return 1;
    // the Pages copy (docs/playground/index.html) is the same file, so it cannot drift
    {
        size_t n;
        char  *page = slurp("build/dist/pinax-playground.html", &n);
        FILE  *f = page && !mkdirs("docs/playground") ? fopen("docs/playground/index.html", "wb") : NULL;
        if (!f || fwrite(page, 1, n, f) != n) {
            fprintf(stderr, "nob: cannot write docs/playground/index.html\n");
            return 1;
        }
        fclose(f);
    }
    printf("nob: wrote build/wasm/pinax.wasm, build/wasm/pinax.mjs and build/dist/pinax-playground.html\n");
    return 0;
}

// ---------------------------------------------------------------------------------------
// Checks
// ---------------------------------------------------------------------------------------

// pinax.h promises to need nothing but <stddef.h> and <stdint.h>, in C99 and later and in C++.
static int check_headers(int *problems) {
    mkdirs("build/check");
    // Each public header alone, in every C and C++ standard the promise names (RFC-0058 B6, D0116),
    // with the compiler of the build and, when it is there, clang.
    static const char *const headers[] = {"pinax.h", "pinax_loop.h", "pinax_host.h"};
    for (size_t h = 0; h < COUNT(headers); ++h) {
        char path[256];
        for (int cpp = 0; cpp < 2; ++cpp) {
            snprintf(path, sizeof path, "build/check/header%zu.%s", h, cpp ? "cpp" : "c");
            FILE *f = fopen(path, "w");
            if (!f)
                return 1;
            fprintf(f, "#include \"%s\"\nint pinax_header_check(void) { return PINAX_OK; }\n", headers[h]);
            fclose(f);
        }
    }
    const char *cc = getenv("CC") ? getenv("CC") : "cc";
    const char *cxx = getenv("CXX") ? getenv("CXX") : "c++";
    const char *compilers[2][2] = {{cc, cxx}, {"clang", "clang++"}};
    char cmd[1024];
    static const char *const standards[] = {"c99", "c11", "c17", "c23"};
    static const char *const cxx_standards[] = {"c++11", "c++20"};
    for (int k = 0; k < 2; ++k) {
        snprintf(cmd, sizeof cmd, "%s --version >/dev/null 2>&1", compilers[k][0]);
        if (k == 1 && system(cmd) != 0)
            continue;
        for (size_t h = 0; h < COUNT(headers); ++h)
            for (size_t i = 0; i < COUNT(standards); ++i) {
                snprintf(cmd, sizeof cmd,
                         "%s -std=%s -Wall -Wextra -Wpedantic -Werror -Iinclude -Isrc/host -fsyntax-only build/check/header%zu.c",
                         compilers[k][0], standards[i], h);
                *problems += run(cmd);
            }
        snprintf(cmd, sizeof cmd, "%s --version >/dev/null 2>&1", compilers[k][1]);
        if (system(cmd) != 0) {
            printf("nob check: no %s; skipping its C++ header check\n", compilers[k][1]);
            continue;
        }
        for (size_t h = 0; h < COUNT(headers); ++h)
            for (size_t i = 0; i < COUNT(cxx_standards); ++i) {
                snprintf(cmd, sizeof cmd,
                         "%s -std=%s -Wall -Wextra -Wpedantic -Werror -Iinclude -Isrc/host -fsyntax-only build/check/header%zu.cpp",
                         compilers[k][1], cxx_standards[i], h);
                *problems += run(cmd);
            }
    }
    FILE *f;
    // The proven adapter, with proven on the include path.
    f = fopen("build/check/adapter.c", "w");
    if (!f)
        return 1;
    fputs("#include \"pinax_proven.h\"\nint pinax_adapter_check(void) { return PINAX_OK; }\n", f);
    fclose(f);
    snprintf(cmd, sizeof cmd,
             "%s -std=c23 -Wall -Wextra -pedantic -Werror -Iinclude -Ivendor/proven/include -Ivendor/proven/math/include -fsyntax-only "
             "build/check/adapter.c", cc);
    *problems += run(cmd);
    return 0;
}

static int check_public(int *problems) {
    FILE *p = popen("git ls-files 2>/dev/null", "r");
    if (!p)
        return 1;
    char line[1024];
    int files = 0;
    while (fgets(line, sizeof line, p)) {
        line[strcspn(line, "\n")] = '\0';
        files++;
        bool ok = false;
        for (size_t k = 0; k < COUNT(public_paths); ++k) {
            size_t len = strlen(public_paths[k]);
            ok |= public_paths[k][len - 1] == '/' ? strncmp(line, public_paths[k], len) == 0
                                                 : strcmp(line, public_paths[k]) == 0;
        }
        if (!ok) {
            fprintf(stderr, "nob check: tracked file outside the public list: %s\n", line);
            (*problems)++;
        }
    }
    pclose(p);
    // Local paths must not appear in public files.
    // The pattern is split so that this file does not match its own scan.
    p = popen("git ls-files -z -- . ':(exclude)vendor/sqlite' | xargs -0 grep -lE '/(o)pt/data|/(h)ome/[a-z]|/(m)nt/[a-z]|/(U)sers/' 2>/dev/null", "r");
    if (p) {
        while (fgets(line, sizeof line, p)) {
            line[strcspn(line, "\n")] = '\0';
            fprintf(stderr, "nob check: local absolute path in public file %s\n", line);
            (*problems)++;
        }
        pclose(p);
    }
    // Pinax's own public sources are ASCII (the Korean README and the vendored tree are not checked).
    p = popen("git ls-files -z -- nob.c include src README.md | LC_ALL=C xargs -0 grep -lP '[^\\x00-\\x7F]' 2>/dev/null", "r");
    if (p) {
        while (fgets(line, sizeof line, p)) {
            line[strcspn(line, "\n")] = '\0';
            if (strcmp(line, "README.md") == 0)
                continue; // its first line links the Korean README by name
            fprintf(stderr, "nob check: non-ASCII character in %s\n", line);
            (*problems)++;
        }
        pclose(p);
    }
    printf("nob check: %d tracked files checked against the public list\n", files);
    return 0;
}

static int cmd_check(void) {
    int problems = 0;
    if (check_headers(&problems) || check_public(&problems))
        return 1;
    if (problems) {
        fprintf(stderr, "nob check: %d problem(s)\n", problems);
        return 1;
    }
    printf("nob check: ok\n");
    return 0;
}

int main(int argc, char **argv) {
    target_t t = {.name = "native", .cc = getenv("CC") ? getenv("CC") : "cc", .ar = "ar", .exe = ""};
    const char *command = "build", *edition = NULL;
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "--target=win64") == 0) {
            t.name = "win64";
            t.cc = getenv("PINAX_WIN64_CC") ? getenv("PINAX_WIN64_CC") : "x86_64-w64-mingw32-gcc";
            t.ar = getenv("PINAX_WIN64_AR") ? getenv("PINAX_WIN64_AR") : "x86_64-w64-mingw32-ar";
            t.exe = ".exe";
        } else if (strcmp(a, "--target=native") == 0) {
        } else if (strcmp(a, "--sanitize") == 0) {
            t.sanitize = true;
        } else if (strcmp(a, "--debug") == 0) {
            t.debug = true;
        } else if (strcmp(a, "--proofs") == 0) {
            t.proofs = true;
        } else if (strcmp(a, "--switch") == 0) {
            t.switch_dispatch = true;
        } else if (strncmp(a, "--edition=", 10) == 0) {
            edition = a + 10;
        } else if (a[0] != '-' && strcmp(command, "build") == 0) {
            command = a;
        } else {
            fprintf(stderr, "nob: unknown option %s\n"
                            "usage: ./nob [build|test|contract|check|freestanding|wasm|dist|abi|shared|all|clean] "
                            "[--target=native|win64] [--sanitize] [--debug] [--proofs] [--switch]\n"
                            "       ./nob core --edition=min|mid|max (PINAX_WITH=PART,... and PINAX_WITHOUT=PART,... change it)\n", a);
            return 2;
        }
    }

    unsigned with, without, no;
    if (!parts_of("PINAX_WITH", &with) || !parts_of("PINAX_WITHOUT", &without) || !parts_of("PINAX_NO", &no))
        return 2;
    without |= no;
    if (edition) {
        const bool min = strcmp(edition, "min") == 0, mid = strcmp(edition, "mid") == 0;
        if (strcmp(command, "core") != 0 || (!min && !mid && strcmp(edition, "max") != 0) || (with & without)) {
            fprintf(stderr, "nob: ./nob core --edition=min|mid|max, and no part both in PINAX_WITH and in PINAX_WITHOUT\n");
            return 2;
        }
        return cmd_custom(&t, ((min ? EDITION_MIN : mid ? EDITION_MID : EDITION_MAX) | with) & ~without, min);
    }
    if (with || (without && strcmp(command, "core") == 0)) {
        fprintf(stderr, "nob: PINAX_WITH, and PINAX_WITHOUT for ./nob core, change an edition: --edition=min|mid|max\n");
        return 2;
    }
    if (without & PART_COMPILER) {
        fprintf(stderr, "nob: pnx and the tests need the compiler; a library without it: ./nob core --edition=E\n");
        return 2;
    }
    build_parts = PARTS_ALL & ~without;

    if (strcmp(command, "build") == 0) {
        char lib[512];
        static char hosted[8192];
        return build_lib(&t, lib, sizeof lib, hosted, sizeof hosted);
    }
    if (strcmp(command, "test") == 0)
        return cmd_test(&t);
    if (strcmp(command, "check") == 0)
        return cmd_check();
    if (strcmp(command, "freestanding") == 0)
        return cmd_freestanding();
    if (strcmp(command, "dist") == 0)
        return cmd_dist(&t);
    if (strcmp(command, "contract") == 0)
        return cmd_contract(&t);
    if (strcmp(command, "wasm") == 0)
        return cmd_wasm();
    if (strcmp(command, "shared") == 0)
        return cmd_shared(&t);
    if (strcmp(command, "core") == 0)
        return cmd_core(&t);
    if (strcmp(command, "abi") == 0) {
        // The binary interface of the public headers against the baselines (RFC-0058 D, D0116); it needs
        // clang (every target compiled only) and the built deliverables for the symbol lines.
        if (!exists("tests/abi/abi.py")) {
            printf("nob: tests/ not present (public checkout): no ABI baselines here\n");
            return 0;
        }
        return run("python3 tests/abi/abi.py");
    }
    if (strcmp(command, "all") == 0)
        return cmd_check() || cmd_freestanding() || cmd_test(&t) || cmd_contract(&t) || cmd_dist(&t) || cmd_core(&t);
    if (strcmp(command, "clean") == 0)
        return run("rm -rf build");
    fprintf(stderr, "nob: unknown command %s\n", command);
    return 2;
}
