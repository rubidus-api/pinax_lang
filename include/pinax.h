/*
 * pinax.h - host interface of the Pinax embeddable scripting language.
 *
 * The whole interface is this one header. It needs only <stddef.h> and <stdint.h>.
 *
 * Threads: a state has no global or thread-local data. Any thread may use a state,
 * but only one at a time. Two states share nothing.
 *
 * Memory: a state lives entirely inside the block given to pinax_open(). Pinax never
 * asks the system for memory. Closing a state does not free the block; the host owns it.
 */
#ifndef PINAX_H
#define PINAX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PINAX_VERSION_MAJOR 0
#define PINAX_VERSION_MINOR 41
#define PINAX_VERSION_PATCH 1
#define PINAX_FORMAT 2 /* source, image and share-file format (RFC-0012); bumped by breaking changes */
/* The binary interface (RFC-0058, D0116): a host compiled against this header runs with any later
 * library of the same PINAX_ABI. Raised only by a release that says so under "Breaking". */
#define PINAX_ABI 1
#define PINAX_VERSION_NUMBER(major, minor, patch) (((uint32_t)(major) << 16) | ((uint32_t)(minor) << 8) | (uint32_t)(patch))

/* How the functions are declared. A host may define PINAX_API itself. Otherwise: with the shared library on
 * Windows a host defines PINAX_SHARED (dllimport); the library defines PINAX_BUILDING too when it builds itself
 * shared (dllexport, or default visibility under -fvisibility=hidden). Static use needs neither. */
#ifndef PINAX_API
#if defined(PINAX_SHARED) && (defined(_WIN32) || defined(__CYGWIN__))
#ifdef PINAX_BUILDING
#define PINAX_API __declspec(dllexport)
#else
#define PINAX_API __declspec(dllimport)
#endif
#elif defined(PINAX_SHARED) && defined(PINAX_BUILDING) && defined(__GNUC__)
#define PINAX_API __attribute__((visibility("default")))
#else
#define PINAX_API
#endif
#endif

/* ---- basic types ------------------------------------------------------------------ */

typedef struct pinax_state pinax_state; /* opaque; lives at the start of the block */
typedef struct pinax_call pinax_call;   /* one running host-word call */

typedef struct { void *ptr; size_t len; } pinax_mem;                /* writable bytes */
typedef struct { const unsigned char *ptr; size_t len; } pinax_str; /* byte view, not NUL-terminated */
/* Names (words, globals, modules, handle types) are NUL-terminated C strings; content
 * (source, bytecode, images, messages, string values) is a pinax_str. */

typedef uint64_t pinax_handle; /* index and generation of a host object; 0 is never valid */
typedef uint32_t pinax_word;   /* a word found by pinax_find(); stable until the state closes */
typedef uint64_t pinax_token;  /* one pending host operation */

typedef enum pinax_err {
    PINAX_OK = 0,
    /* outcomes that are not failures */
    PINAX_SUSPENDED = 1,      /* instruction budget ran out; pinax_resume() continues */
    PINAX_WAITING = 2,        /* every runnable task waits for a host operation */
    PINAX_PENDING = 3,        /* returned by an awaitable host word: result comes later */
    /* a fault that ended the script, or a failure it passed up to the host */
    PINAX_ERR_FAILED = 0x100,
    PINAX_ERR_OVERFLOW = 0x101, /* integer overflow */
    PINAX_ERR_DIV_ZERO = 0x102, /* division by zero */
    PINAX_ERR_RANGE = 0x103,    /* index outside a declared capacity */
    PINAX_ERR_FULL = 0x104,     /* a declared capacity is used up */
    PINAX_ERR_DEPTH = 0x105,    /* call depth limit */
    PINAX_ERR_STALE = 0x106,    /* handle or pool slot used after release */
    PINAX_ERR_CANCELLED = 0x107,
    PINAX_ERR_INTERRUPTED = 0x108,
    PINAX_ERR_DEADLOCK = 0x109, /* every task left waits for a queue that nothing will change */
    /* failures of the interface itself */
    PINAX_ERR_ARGUMENT = 0x200,
    PINAX_ERR_NO_ROOM = 0x201,   /* the block is too small; see pinax_needed() */
    PINAX_ERR_SYNTAX = 0x202,    /* load: source does not parse */
    PINAX_ERR_TYPE = 0x203,      /* load: stack effect or type check failed */
    PINAX_ERR_NOT_FOUND = 0x204,
    PINAX_ERR_SIGNATURE = 0x205, /* a word exists but its signature differs from the one asked for */
    PINAX_ERR_FORMAT = 0x206,    /* bytecode or image of another format, layout or code */
    PINAX_ERR_STATE = 0x207,     /* call not allowed now (for example load while running) */
    /* From here: the failure codes a program declares (err NAME), in the order the state declares
     * them; pinax_error_text() names them. A value is written for every code, so that none moves. */
    PINAX_ERR_PROGRAM = 0x400,
    PINAX_ERR_MAX_ = 0x7fffffff /* not a code: the enum holds every program code and stays int-sized */
} pinax_err;

/* ---- opening and closing ---------------------------------------------------------- */

/* Capacities. Zero means "default".
 * struct_size (RFC-0058 B2): a struct that carries it is taken at its own sizeof and at the earlier sizes
 * listed with it, nothing in between; the fields past a smaller size count as 0. A size the library does
 * not know is refused (PINAX_ERR_ARGUMENT). pinax_config also takes PINAX_CONFIG_SIZE_NO_KEY, the size it
 * had before hash_key. The other structs with struct_size have one size so far. */
typedef struct pinax_config {
    size_t   struct_size;   /* sizeof(pinax_config) */
    uint32_t int_slots;     /* I bank: 64-bit slots */
    uint32_t str_slots;     /* S bank: string view slots */
    uint32_t reserved_0;    /* must be 0 (was float_slots: a float is the bits of a double in an I slot, D0112) */
    uint32_t region_bytes;  /* byte region of the main task */
    uint32_t handle_slots;  /* host objects alive at once */
    uint64_t budget;        /* instructions per call or resume; 0 = unlimited */
    /* load diagnostics; may be NULL. It may call only the functions that read the state (spec 19, Callbacks). */
    void (*diag)(void *user, pinax_str file, uint32_t line, uint32_t column, pinax_str message);
    void *diag_user;
    /* Key of the hash that lookup indexes use. Give 16 random bytes when scripts index text
     * that comes from outside (names, words, request fields): without a secret key, whoever
     * chooses the keys can make every lookup slow. All zero means a fixed built-in key: fine
     * for trusted data, no protection otherwise. The key is kept in the state and its images. */
    unsigned char hash_key[16];
    uint32_t host_slots;    /* host procedures and extern functions the state can hold (184 bytes each on a
                             * 64-bit machine); 0: 96, the most: 65535. An image keeps the slots it was saved with. */
    uint32_t reserved_1;    /* must be 0 */
} pinax_config;
#define PINAX_CONFIG_SIZE_NO_KEY offsetof(pinax_config, hash_key)
#define PINAX_CONFIG_SIZE_NO_HOST_SLOTS offsetof(pinax_config, host_slots)

PINAX_API pinax_err pinax_open(pinax_mem block, const pinax_config *config, pinax_state **out);
PINAX_API void      pinax_close(pinax_state *state); /* closes the handles still open */

/* After PINAX_ERR_NO_ROOM: at least the block size that would have been enough (the size of
 * what was being taken when the block ran out; a load may take more after that). */
PINAX_API size_t    pinax_needed(const pinax_state *state);
/* The library's version, PINAX_VERSION_NUMBER of its MAJOR, MINOR and PATCH, and its PINAX_ABI. A host
 * checks once, at start, that the library it runs with is one it was compiled for: */
PINAX_API uint32_t  pinax_version(void);
PINAX_API uint32_t  pinax_abi(void);
#define PINAX_ABI_OK() \
    (pinax_abi() == PINAX_ABI && \
     pinax_version() >= PINAX_VERSION_NUMBER(PINAX_VERSION_MAJOR, PINAX_VERSION_MINOR, PINAX_VERSION_PATCH))
/* What this build of the library holds: any of these bits. A library is built without some parts by choice (an
 * edition, PINAX_NO_JSON and the like); a program that needs a missing one is refused when it is loaded. Callable at
 * any time, from a callback too. A library of another version may set bits this header does not name. */
enum {
    PINAX_FEATURE_REX        = 1,   /* the standard modules a build may leave out */
    PINAX_FEATURE_JSON       = 2,
    PINAX_FEATURE_CSV        = 4,
    PINAX_FEATURE_SHEET      = 8,
    PINAX_FEATURE_TOML       = 16,
    PINAX_FEATURE_MD         = 32,
    PINAX_FEATURE_COMPILER   = 64,  /* pinax_load and pinax_eval take source */
    PINAX_FEATURE_NATIVE     = 128, /* exported code can be attached */
    PINAX_FEATURE_FAST_FLOAT = 256, /* the fast text of a float, with its tables */
    PINAX_FEATURE_FAST_CRC   = 512, /* crc32 with its tables */
    PINAX_FEATURE_FAILURE_TRACE = 1024 /* PINAX_TRACE_FAILURE is kept */
};
PINAX_API uint32_t  pinax_features(void);
/* Text of the last failure, valid until the next call on this state. */
PINAX_API pinax_str pinax_error_text(const pinax_state *state);

/* ---- host words ------------------------------------------------------------------- */

/*
 * Arguments and results of one call, by type. A word declared
 *     (name str, count int, flags int gives total int)
 * finds name in s[0], count in i[0], flags in i[1], and stores total in ri[0].
 * The integer pointers go straight into the state's bank: nothing is converted or copied.
 * The string arrays exist only for this call (a script holds a string as a segment and an
 * offset, never as an address); the bytes they point to are not copied.
 * bool, characters, handles and distinct types over int all count as int.
 */
typedef struct pinax_args {
    const int64_t   *i;  int64_t   *ri;
    const pinax_str *s;  pinax_str *rs;
    const double    *reserved_f;  double *reserved_rf; /* must be NULL; not read (a float is an int's bits, D0112) */
} pinax_args;

typedef pinax_err (*pinax_host_fn)(pinax_call *call, void *user, const pinax_args *args);

/* Flags are macros, so that every bit up to 31 can be one; a bit this library does not know is
 * refused with PINAX_ERR_ARGUMENT (RFC-0058 B4). */
#define PINAX_WORD_PURE      (1u << 0) /* no effect outside its results; may be folded or run in parallel */
#define PINAX_WORD_AWAITABLE (1u << 1) /* may return PINAX_PENDING */
#define PINAX_WORD_KEEP_STR  (1u << 2) /* string results point to memory that outlives the state */
/* What a host word touches outside the state, for the effects of the words that call it
 * (pinax_word_effects). A word with neither, and not PURE, counts as both. */
#define PINAX_WORD_READS     (1u << 3) /* reads it: an input, a file, the clock, the environment */
#define PINAX_WORD_WRITES    (1u << 4) /* changes it: an output, a file, a command, a setting */

typedef struct pinax_word_def {
    const char   *name;      /* word name as scripts see it */
    const char   *signature; /* "(a int, b str gives r int)"; checked once, here */
    pinax_host_fn fn;
    void         *user;
    uint32_t      flags;
} pinax_word_def;

/* Makes the words visible to scripts as module `module`. Before the scripts that use them load.
 * On a state opened from an image (or cloned), it gives the image's host words again: each
 * must be one of them, with the same signature and flags (else PINAX_ERR_NOT_FOUND or
 * PINAX_ERR_SIGNATURE). Until all of them are given, runs answer PINAX_ERR_NOT_FOUND. */
PINAX_API pinax_err pinax_register(pinax_state *state, const char *module,
                                   const pinax_word_def *defs, size_t count);

/* Inside a host word. A string result not flagged KEEP_STR is copied into the caller's region. A host word may
 * call these, pinax_find with PINAX_FIND_NESTED, pinax_global_find, pinax_run, the handle functions and the
 * functions that read the state; any other call into the state is refused (spec 19, Callbacks). */
PINAX_API pinax_state *pinax_call_state(pinax_call *call);
/* `bytes` of the state's block that belong to the host under `name` (15 characters at most), zero the first time
 * and aligned to 16; asked again by the same name and size, the same memory, as it was left. A host word's data that
 * is of the state goes here: an image and a clone carry it, at another address, so it holds no pointer. Taken
 * before code is loaded (PINAX_ERR_STATE after; PINAX_ERR_NO_ROOM past 8 names or the block); found at any time,
 * from a host word too. Another size under a taken name is PINAX_ERR_ARGUMENT. */
PINAX_API pinax_err pinax_store(pinax_state *state, const char *name, size_t bytes, void **out);
PINAX_API pinax_mem    pinax_call_alloc(pinax_call *call, size_t bytes); /* caller's region; len 0 = full */
PINAX_API pinax_token  pinax_call_pending(pinax_call *call);             /* then return PINAX_PENDING */
/* A parameter written `buffer` in a host word's signature takes a buffer the script declared;
 * the word finds it in args->i like an integer and hands that value to this function. It
 * counts `written` more bytes as part of the buffer's contents and gives the free room after
 * them: ask with 0, fill the room, then tell how much was filled. When `written` is more than
 * the room, or the value is not a buffer, nothing changes and the answer is {NULL, 0}. To read
 * a buffer, let the script pass its contents as a str. */
PINAX_API pinax_mem    pinax_call_buffer(pinax_call *call, int64_t buffer, size_t written);

/* A host word registered PINAX_WORD_AWAITABLE may start an operation, take a token for it with
 * pinax_call_pending() and return PINAX_PENDING. The run that called it then waits: a task
 * gives way to the others, and when nothing else can run pinax_run() or pinax_resume() answers
 * PINAX_WAITING. The host finishes the operation with pinax_complete() and calls pinax_resume().
 *
 * Finishes a pending operation; the waiting task becomes runnable. results may be NULL on failure.
 * results->ri and results->rs hold the word's results from index 0; strings are copied. An
 * outcome other than PINAX_OK is the word's failure when its signature has `or fail`, and a
 * fault of the run otherwise. PINAX_ERR_NOT_FOUND: no run waits for this token (the run that
 * did has ended in a fault, say).
 * Like every call, only from the thread that is using the state: a completion that arrives on
 * another thread must be handed over by the host first. */
PINAX_API pinax_err pinax_complete(pinax_state *state, pinax_token token,
                                   pinax_err outcome, const pinax_args *results);

/* ---- C libraries named by scripts --------------------------------------------------- */

/*
 * A script's `extern name (...) from "lib"` asks the host for the function ("lib", "name").
 * With `as other` at the end the script calls it `other`; the symbol asked for is still
 * "name". Pinax does not load libraries itself: with no resolver, or when it returns NULL,
 * the load fails.
 * Only integer, handle and string arguments and one integer or handle result are callable
 * this way; anything else needs a host word.
 *
 * How the function is called: every integer and every handle's object pointer is one
 * intptr_t argument, in the order written; a `str` is two arguments, (const char *, size_t),
 * and is not NUL-terminated; a `cstr` is one const char * to a NUL-terminated copy that lives
 * for the call. At most eight C arguments. The result is read as one intptr_t, so a function
 * returning a narrower type (int), taking a double or a struct by value, or taking variable
 * arguments cannot be named: wrap it in a host word. A null pointer where a handle is the
 * result is a failure. A function given an `owned` handle takes the object over; the type's
 * close function is not called for it. A wrong signature in the script is undefined behaviour
 * in C: a host that runs scripts it does not trust sets no resolver.
 */
typedef void (*pinax_extern_fn)(void);
typedef pinax_extern_fn (*pinax_resolve_fn)(void *user, pinax_str library, pinax_str symbol); /* calls nothing of the state */
/* On a state opened from an image, setting the resolver asks it at once for every extern
 * function of the image. */
PINAX_API void pinax_set_resolver(pinax_state *state, pinax_resolve_fn resolve, void *user);

/* A resolver that also describes the C function it gives (RFC-0058 F, D0116): its C layout, which the load
 * compares with the layout the script's declaration makes, refusing a difference with PINAX_ERR_SIGNATURE (the
 * error text names both). The script's names and distinct types do not matter, only what is passed: so a host
 * that runs scripts it does not trust can allow `extern` for a closed list of functions it has described. A
 * layout that matches does not make the function safe: the script still chooses every value, so the list
 * holds only functions that are safe for any value of their layout.
 * The library zeroes `layout` and sets its struct_size before the call; the resolver fills it and answers the
 * function, or NULL. Once set on a state, pinax_set_resolver is refused on it and on its clones. Setting it
 * checks at once every extern the state already has (those of an image, those an untyped resolver linked) and answers PINAX_ERR_SIGNATURE for the
 * first that differs (that one stays unresolved). pinax_clone_with(KEEP_HOSTS) keeps it. */
enum {
    PINAX_C_NONE = 0,   /* no result */
    PINAX_C_INT = 1,    /* an intptr_t: an integer, a bool, a character, a distinct type over int */
    PINAX_C_STR = 2,    /* two arguments, (const char *, size_t), not NUL-terminated */
    PINAX_C_CSTR = 3,   /* one const char *, NUL-terminated, valid for the call */
    PINAX_C_HANDLE = 4, /* the object pointer of a handle of the type named in arg_type / result_type */
    PINAX_C_OWNED = 5   /* the same, and the function takes the object over (`owned`): an argument only */
};
typedef struct pinax_c_layout {
    size_t      struct_size;  /* sizeof(pinax_c_layout) */
    uint32_t    n_args;       /* the parameters of the script's declaration, at most 8 */
    uint8_t     arg[8];       /* PINAX_C_... for each */
    uint8_t     result;       /* PINAX_C_NONE, PINAX_C_INT or PINAX_C_HANDLE */
    uint8_t     fails;        /* 1: the declaration says `or fail` (a NULL handle result is the failure) */
    const char *arg_type[8];  /* the handle type of a PINAX_C_HANDLE or PINAX_C_OWNED argument */
    const char *result_type;  /* the handle type of a PINAX_C_HANDLE result */
} pinax_c_layout;
typedef pinax_extern_fn (*pinax_typed_resolve_fn)(void *user, pinax_str library, pinax_str symbol, pinax_c_layout *layout);
PINAX_API pinax_err pinax_set_typed_resolver(pinax_state *state, pinax_typed_resolve_fn resolve, void *user);

/* ---- host objects ----------------------------------------------------------------- */

/* A kind of host pointer scripts can hold as a use-once value of type `name`. close may be NULL; it may call
 * only pinax_handle_get and pinax_handle_release on the state (spec 19, Callbacks).
 * A name given again with the same close and user gets the number it has (two modules share the
 * type); with another close or user it is refused. On a state opened from an image, a type of the
 * image is given again by its name and gets its number back; another name is refused. */
PINAX_API pinax_err pinax_handle_type(pinax_state *state, const char *name,
                                      void (*close)(void *object, void *user), void *user,
                                      uint32_t *out_type);
PINAX_API pinax_err pinax_handle_new(pinax_state *state, uint32_t type, void *object, pinax_handle *out);
PINAX_API void     *pinax_handle_get(pinax_state *state, uint32_t type, pinax_handle handle); /* NULL if stale */
PINAX_API pinax_err pinax_handle_release(pinax_state *state, uint32_t type, pinax_handle handle);

/* ---- host memory as globals --------------------------------------------------------- */

/* Gives the storage of a global the script declares `bound`: a scalar, an array (of integers,
 * of str(N), of records) or a buffer. `bytes` must be the declared size. A buffer's memory
 * begins with its length, a uint64_t, and its declared bytes follow (so `bound buffer b 100`
 * takes 108 bytes); the length found there at binding must not exceed the declared size.
 * Until a global is bound it has storage of its own. Bind again after pinax_image_open(). The
 * memory must outlive the state. Refused (PINAX_ERR_STATE) while a run is suspended or waits, or
 * from inside a host word: the run may hold views into the storage it has. So are pinax_share()
 * and pinax_share_file(). */
PINAX_API pinax_err pinax_bind(pinax_state *state, const char *global, void *memory, size_t bytes);

/* Where a declared global lives, to read or write it in place between calls. `number` is what a
 * word with a collection parameter (`l list int`, `q queue int`, `b buffer`) takes as that
 * argument, an integer. A number of a collection of another kind or element size is the fault
 * PINAX_ERR_STATE where the word uses it. */
typedef struct pinax_global {
    void    *ptr;
    size_t   element_bytes;
    size_t   capacity; /* declared element count; 1 for a scalar */
    pinax_str type;    /* type as written in the declaration */
    int64_t  number;
} pinax_global;
PINAX_API pinax_err pinax_global_find(pinax_state *state, const char *name, pinax_global *out);

/* Read-only sharing between states. A global the script declares `shared` (a scalar, array, list,
 * buffer or index) has no storage of its own: this gives it the storage of the global `from` of
 * `source`, without copying. Kind, type and capacity must be those of that declaration (else
 * PINAX_ERR_SIGNATURE); an index also needs the same hash_key, and its table shared first from
 * the same source. A list keeps the length it has now. From then on `source` is frozen: it does
 * not run or load any more (PINAX_ERR_STATE), so its bytes do not change, and states on other
 * threads may read them at the same time. It must stay open while a state uses what it lent.
 * Nothing a script does writes a shared global (refused at load). Until every shared global is
 * given, runs are refused with PINAX_ERR_NOT_FOUND; the code of a load reads them as empty. After
 * pinax_image_open() or pinax_clone(), give them again. */
PINAX_API pinax_err pinax_share(pinax_state *state, const char *global, pinax_state *source, const char *from);

/* The same from a file, for states in several processes. pinax_share_save() writes every global
 * of `source` that can be shared (not those it declares `shared` itself) into one file without
 * addresses; pinax_share_size() is its length. A process maps the file read-only (the host
 * library's pinax_map_file()) and gives a shared global from it with pinax_share_file(), with
 * the checks of pinax_share() (the hash_key is the file's). The file's head, the size of each
 * global, the lengths and every slot of an index are checked (PINAX_ERR_FORMAT); its bytes are
 * otherwise trusted as an image is. `file` starts 16-byte aligned and outlives the states that
 * read it; nothing is frozen. */
PINAX_API size_t    pinax_share_size(const pinax_state *source);
PINAX_API pinax_err pinax_share_save(const pinax_state *source, pinax_mem out, size_t *written);
PINAX_API pinax_err pinax_share_file(pinax_state *state, const char *global, pinax_str file, const char *from);

/* ---- loading ----------------------------------------------------------------------- */

enum {
    PINAX_LOAD_CODE = 0, /* declarations and words */
    PINAX_LOAD_DATA = 1  /* declarations and data only: no word definitions, nothing runs;
                            uses a small budget proportional to the source size, not config.budget */
};
/* Compiles the source and then runs, once, the code written outside definitions.
 *  - A state takes any number of sources, one after the other; each adds to the program. `name`
 *    is the name of the module the source is: a later source writes `use name` and then
 *    name.word for what this one marked `export` (a data source exports all it declares). A
 *    module must be loaded before a source that uses it. A name that is not written like a word
 *    (a path, say) or NULL loads a source no other can use; a name already taken by a module
 *    is refused with PINAX_ERR_STATE.
 *  - A fault in that code fails the load with the fault's number and nothing of this load stays
 *    loaded: no word, no global. The same holds for every other load error. The sources loaded
 *    before stay as they were, except for what the failed code stored into their globals; what
 *    host words did before the fault is not undone either. The state can be loaded again.
 *  - PINAX_LOAD_CODE: that code runs on config.budget like any other. When the budget runs out
 *    pinax_load() returns PINAX_SUSPENDED and pinax_resume() continues it; until it has finished
 *    pinax_run() is refused, and a fault met while resuming fails the load as above.
 *  - PINAX_LOAD_DATA: a source that does not finish inside its own small budget fails the load. */
PINAX_API pinax_err pinax_load(pinax_state *state, const char *name, pinax_str source, uint32_t mode);
/* A capacity a source writes `host` (`tasks handlers host`, `list seen int host`) is the number given
 * here, before the load: `name` is the declaration's name, "handlers" for the first source loaded and
 * "module.handlers" for a module's. Giving a name again replaces its number. A load that meets `host`
 * for a name not given is refused with a message that names it. At most 16 names of up to 47 bytes;
 * values 1 to 2^31 - 1. */
PINAX_API pinax_err pinax_capacity(pinax_state *state, const char *name, uint32_t value);
/* Loads a program pinax_bytecode_save() wrote (the same release of the library) into a state that holds no program.
 * The bytes are checked, whoever made them: PINAX_ERR_FORMAT. Host words are found by name and signature, so register
 * them first. The globals begin empty and nothing runs. Such a state takes no source after it. */
PINAX_API pinax_err pinax_load_bytecode(pinax_state *state, pinax_str bytecode);
/* Writes the program of the state as bytes for pinax_load_bytecode(): its code, declarations and module names, not what
 * its globals hold now. *written is the length of it all, also with PINAX_ERR_NO_ROOM, when `out` is too small (a NULL
 * ptr with len 0 asks for the length). PINAX_ERR_STATE: the state holds no program, a load has not finished, or a
 * source has code outside definitions, which loading would not run (write it as a word the host runs), or a word was
 * redefined with the same signature: load the sources into a fresh state and save that one. */
PINAX_API pinax_err pinax_bytecode_save(pinax_state *state, pinax_mem out, size_t *written);
/* One line at the top level, as in an interactive session (the text may be several lines).
 *  - All the texts given to pinax_eval() are one module, the session: a line sees what the
 *    lines before it defined and the modules they opened with `use`. Sources loaded with
 *    pinax_load() do not see the session's names.
 *  - The session has a stack that stays from line to line: a line starts with what the lines
 *    before it left and is checked as a word from that stack to the stack it leaves. It holds
 *    at most 16 values (int and the types over it, bool, err, str of at most 255 bytes, a handle
 *    that is not owned); a line that would leave more, or a longer str, is refused or faults. It
 *    is read with pinax_eval_count() and pinax_eval_value(), emptied by pinax_eval_clear() or by
 *    a line that begins with the tool word `clear`. A load or a run leaves it as it is; an image
 *    and a clone do not carry it.
 *  - The tool words that exist only here answer through config.diag: `list_words` and `stack`
 *    (the types on the stack at that place: "stack: int str") with line 0, one message each;
 *    `see`, after which every definition in the text is listed, one message for each of its
 *    lines (that line number, column 0): "stack: int str".
 *  - `word NAME ...` with the name of a word an earlier text defined redefines it (`redefine
 *    word NAME ...` says the same; one in a text, not while a task is alive). With the same
 *    signature, code that calls it runs the new one. With another, the new word takes the name
 *    and the words compiled before keep calling the old body; a message with line 0 names them:
 *    "2 words still call the old sq: quad, cube".
 *  - A text that ends inside a definition or a block answers PINAX_ERR_SYNTAX with an error
 *    text that begins "unfinished:"; give the longer text when the rest has come.
 *  - A text that is refused or ends in a fault leaves nothing behind: the session stack is as
 *    it was before it. A name that exists is not defined again. */
PINAX_API pinax_err pinax_eval(pinax_state *state, pinax_str line);

/* The session stack: pinax_eval_count() values, the deepest at index 0. A str points into the
 * state and stays valid until the next pinax_eval() or pinax_eval_clear(); the type's name
 * until the next load, eval or run. */
enum {
    PINAX_VALUE_INT = 1, /* also characters, handles and distinct types over int */
    PINAX_VALUE_BOOL = 2,
    PINAX_VALUE_STR = 3, /* also distinct types over str */
    PINAX_VALUE_ERR = 4
};
typedef struct pinax_value {
    uint32_t  kind;  /* PINAX_VALUE_... */
    int64_t   i;     /* the integer; 0 or 1 for a bool; the error's number for an err */
    pinax_str s;     /* the bytes of a str; the error's name ("not_found") for an err */
    pinax_str type;  /* the type as the source writes it: "int", "str", "file", "metres" */
} pinax_value;
PINAX_API uint32_t  pinax_eval_count(const pinax_state *state);
PINAX_API pinax_err pinax_eval_value(const pinax_state *state, uint32_t index, pinax_value *out);
/* Empties the session stack. */
PINAX_API void      pinax_eval_clear(pinax_state *state);

/* What a word may do beyond its stack and locals, worked out from its code and the code of every
 * word it calls (RFC-0040 part G). A call through a word value counts every word of that
 * signature; a spawned task, every word without parameters and results; a C function of `extern`
 * counts as anything. 0 in `effects`: the word uses only its stack and locals. */
#define PINAX_EFFECT_READS_GLOBALS  (1u << 0)
#define PINAX_EFFECT_WRITES_GLOBALS (1u << 1) /* also a list's length, a queue, a task set */
#define PINAX_EFFECT_READS_OUTSIDE  (1u << 2) /* through a host word (PINAX_WORD_READS) */
#define PINAX_EFFECT_WRITES_OUTSIDE (1u << 3) /* through a host word (PINAX_WORD_WRITES) */
#define PINAX_EFFECT_YIELDS         (1u << 4) /* may give way to other tasks or wait for the host */
#define PINAX_EFFECT_FAILS          (1u << 5) /* its signature says `or fail` */
#define PINAX_EFFECT_ANYTHING       (1u << 6) /* calls a C function of extern */
typedef struct pinax_effects {
    size_t      struct_size;       /* sizeof(pinax_effects) */
    uint32_t    effects;           /* PINAX_EFFECT_... */
    uint32_t    n_modules;         /* the host modules whose words it may call */
    const char *module[16];        /* the names of the first 16, valid while the state is open */
    uint32_t    module_effects[16]; /* for each: PINAX_EFFECT_READS_OUTSIDE, _WRITES_OUTSIDE */
} pinax_effects;
/* PINAX_ERR_NOT_FOUND for a word number the state does not have; PINAX_ERR_NO_ROOM when the
 * block has no room for the walk (a bit and four bytes for each word); PINAX_ERR_STATE while a
 * run is suspended or a host word runs. */
PINAX_API pinax_err pinax_word_effects(pinax_state *state, pinax_word word, pinax_effects *out);

/* A dot that ends a statement (`3 4 add .`) is a barrier: every effect begun before it is
 * finished before what follows. The host's part is this function, called at each dot and at the
 * end of the code of a load or a session line (also one that faults): it writes what the host
 * words hold back (buffered output, a file's writes) and waits for what they started in the
 * background. It may call only the functions that read the state (spec 19, Callbacks); any other call is
 * refused. NULL (the default): nothing to finish. A clone keeps
 * it; an image does not. A comma that ends a statement waits for nothing. */
PINAX_API void      pinax_on_barrier(pinax_state *state, void (*barrier)(void *user), void *user);

/* After a run that ended with a fault: the locals of the word the fault happened in, as they
 * were then, with their names (code compiled from source carries them; a container without
 * local records gives none). `index` counts from 0; past the last, PINAX_ERR_NOT_FOUND. At
 * most 16 locals are kept, while their names, types and str bytes fit in 1 KB; a str value is
 * cut to its first 32 bytes. Valid until the next run that ends, with a fault or without. */
PINAX_API pinax_err pinax_fault_local(const pinax_state *state, uint32_t index, pinax_str *name, pinax_value *out);
/* The calls a fault came through, and the places a failure passed (RFC-0061): one frame a call. `index` counts from 0;
 * past the last, or when there is nothing to tell, PINAX_ERR_NOT_FOUND. A reading function: a callback may call it.
 *  PINAX_TRACE_FAULT    the calls of the last run that ended with a fault, the innermost first; valid as long as
 *                       pinax_fault_local() is, also after a load that was undone, and in a task fault's function the task's
 *  PINAX_TRACE_FAILURE  the places the last failure (`or fail`) was passed on from, where it began first
 *  PINAX_TRACE_NOW      the calls of a suspended or waiting run, or, inside a host function, of the run that called it
 *                       (its innermost frame then has no line)
 * At most the 24 innermost and the 8 outermost calls are kept, and the first 16 and the last 16 places; a frame between
 * them, PINAX_FRAME_SKIPPED, says how many are not. A call in the last place of a procedure takes its frame over: such
 * calls are told by one frame PINAX_FRAME_TAIL, the procedure the first of them was made from, when the run
 * began with it or it was called by its name. module and word live until the next call that runs or loads. */
typedef struct pinax_frame {
    size_t    struct_size;  /* sizeof(pinax_frame) */
    pinax_str module, word; /* "" when there is no name */
    uint32_t  line;         /* 0: not known (code without lines) */
    uint32_t  kind;         /* PINAX_FRAME_... */
    uint32_t  skipped;      /* PINAX_FRAME_SKIPPED: how many */
    uint32_t  reserved;
} pinax_frame;
enum {
    PINAX_FRAME_CALL    = 0,
    PINAX_FRAME_TOP     = 1, /* the code outside definitions, or a line of a session */
    PINAX_FRAME_TAIL    = 2,
    PINAX_FRAME_TASK    = 3, /* the run that resumed the task the frames before belong to: where it did */
    PINAX_FRAME_SKIPPED = 4
};
enum { PINAX_TRACE_FAULT = 0, PINAX_TRACE_FAILURE = 1, PINAX_TRACE_NOW = 2 };
PINAX_API pinax_err pinax_trace_frame(const pinax_state *state, uint32_t which, uint32_t index, pinax_frame *out);

/* A task of a set declared `apart` (tasks NAME count depth region apart) that faults ends alone;
 * the run goes on. This counts them since the state opened; `last`, when not NULL, gets where the
 * last one happened and why ("module:line: error"), and pinax_fault_local() reads its locals until
 * the next run ends. */
PINAX_API uint64_t pinax_task_faults(const pinax_state *state, pinax_str *last);
/* What a task of an `apart` set was told it is (n task_tag; 0 if it never said) and how it ended. */
typedef struct pinax_task_fault {
    pinax_err err;   /* the fault */
    int64_t   tag;   /* the task's tag */
    pinax_str where; /* "module:line: error", valid during the call */
} pinax_task_fault;
/* Called once for each task of an `apart` set that faults, at the fault, before the task's slot is
 * used again; inside it pinax_fault_local() reads that task's locals. It may call only the functions
 * that read the state (pinax_fault_local, pinax_task_faults, pinax_error_text): the run is in the
 * middle. NULL removes it. An image and a clone forget it, as they forget host words. */
typedef void (*pinax_task_fault_fn)(void *user, const pinax_state *state, const pinax_task_fault *fault);
PINAX_API pinax_err pinax_on_task_fault(pinax_state *state, pinax_task_fault_fn fn, void *user);

/* ---- running ----------------------------------------------------------------------- */

#define PINAX_FIND_NESTED (1u << 0) /* the word will be run from inside a host word */
/* Looks a word up and checks that it has exactly this signature. A plain name is a word of the
 * first source loaded; "module.word" is a word of that module, exported or not, and
 * "module.test.name" one of its tests. A word that may yield cannot
 * be run from inside a host word (the C stack is in the way): with PINAX_FIND_NESTED such a
 * word is refused here with PINAX_ERR_SIGNATURE, and pinax_run() inside a host word accepts
 * only words found with that flag. */
PINAX_API pinax_err pinax_find(pinax_state *state, const char *name, const char *signature,
                               uint32_t flags, pinax_word *out);

/* The words of a state, one by one: index 0, 1, 2 ... until PINAX_ERR_NOT_FOUND. `module` is
 * empty for a source loaded under no module name; "module.name" (or the name alone, for the
 * first source) is what pinax_find() takes. Tests are listed too, as "test.name". The strings
 * stay valid as long as the words do. */
typedef struct pinax_word_info {
    pinax_word word;
    pinax_str  module, name, signature;
} pinax_word_info;
PINAX_API pinax_err pinax_word_at(const pinax_state *state, uint32_t index, pinax_word_info *out);

/* Runs a word. args->i/s are the inputs; results are written through ri/rs and stay
 * valid until the next call on this state. PINAX_SUSPENDED and PINAX_WAITING are not failures.
 * From inside a host word the word runs to its end before pinax_run() returns: when the
 * instruction budget runs out there the answer is PINAX_ERR_INTERRUPTED, and the host word
 * should pass it on. */
PINAX_API pinax_err pinax_run(pinax_state *state, pinax_word word, const pinax_args *args);
/* Continues after PINAX_SUSPENDED, or after pinax_complete() following PINAX_WAITING. results is
 * where the outputs of the original pinax_run() land; pass the same pointers again. */
PINAX_API pinax_err pinax_resume(pinax_state *state, const pinax_args *results);
/* Gives up a run that is suspended (PINAX_SUSPENDED) or waiting (PINAX_WAITING), as a fault
 * would end it: the handles the run opened are closed, its tasks are freed, and pinax_complete()
 * answers PINAX_ERR_NOT_FOUND for its pending tokens. What it already stored in globals stays. A suspended load
 * is taken back as a failed one is. The state then takes the next pinax_run(). Answers
 * PINAX_ERR_STATE when nothing is suspended or a host word is running. */
PINAX_API pinax_err pinax_abort(pinax_state *state);
PINAX_API void      pinax_set_budget(pinax_state *state, uint64_t instructions);

/* A trace of the lines of words. While `trace` is set, the compiler puts an instruction at the start of every
 * line of a word body (not of the top level), in what is loaded or evaluated meanwhile; code compiled before,
 * or with no trace set, holds none and pays nothing. When such a line is about to run the host is called with
 * the line (of its source) and the word. If it answers non-zero the run is suspended before the line (a breakpoint):
 * the call that ran answers PINAX_SUSPENDED, and pinax_resume() goes on from that line, not calling the function
 * for it again. pinax_fault_local() reads the locals the word holds there, by the
 * same records as at a fault. The function may call only what reads the state (pinax_fault_local,
 * pinax_error_text). While set, the state keeps `trace` and `user` (an image does not carry them);
 * pinax_set_trace(state, NULL, NULL) stops new code from holding the instruction (what holds it
 * runs on and calls nothing). Exported C (pinax_export) leaves the instruction out. */
PINAX_API void      pinax_set_trace(pinax_state *state, int (*trace)(void *user, uint32_t line, pinax_str word), void *user);

/* ---- images and copies -------------------------------------------------------------- */

/* An image is the whole state: its code and declarations, globals, registers, region and
 * suspended runs and tasks; a head of 64 bytes and the used part of the block, as they are.
 * pinax_image_size() is its length. Saving is refused (PINAX_ERR_STATE) while a host word runs
 * or a load has not finished. */
PINAX_API size_t    pinax_image_size(const pinax_state *state);
PINAX_API pinax_err pinax_image_save(const pinax_state *state, pinax_mem out, size_t *written);
/* A state restored from an image. When `image` begins where `block` does (an image read or
 * mapped there, private and writable), it is opened in place without copying; the state then
 * lives in that memory and writes to it. A block that is not 16-byte aligned costs one move.
 * Otherwise the image is copied into the block. The block holds the image and what the state
 * will add (further loads); `config` gives the budget and diag, the rest is the image's.
 * Handles are closed (without their close functions: the objects were the other process's),
 * bound globals are back on their own storage, operations a run waited for come back
 * interrupted. Host words, handle types and extern functions are given again by name
 * (pinax_register, pinax_handle_type, pinax_set_resolver); bound globals are bound again.
 * An image of another format or another build's memory layout is PINAX_ERR_FORMAT. An image
 * is trusted like bound memory: it is not checked as bytecode is. */
PINAX_API pinax_err pinax_image_open(pinax_mem block, pinax_str image, const pinax_config *config,
                                     pinax_state **out);
/* A second state with the same code and data, in its own block: an image of the source saved
 * into the block and opened there. As after pinax_image_open(), host words, handle types,
 * extern functions and bound globals are given again; the source is not changed. */
PINAX_API pinax_err pinax_clone(const pinax_state *source, pinax_mem block, pinax_state **out);
/* pinax_clone with flags. PINAX_CLONE_KEEP_HOSTS: the clone keeps what the source was given in this
 * process, with the same user pointers: its host words, handle types (close functions), extern
 * functions and resolver, its exported code (pinax_native_attach) and its task fault function
 * (pinax_on_task_fault). Bound globals are still bound again, and handles still do not pass. */
#define PINAX_CLONE_KEEP_HOSTS (1u << 0)
PINAX_API pinax_err pinax_clone_with(const pinax_state *source, pinax_mem block, uint32_t flags, pinax_state **out);

/* ---- exported code ------------------------------------------------------------------ */

/* The code of a program written out as C by `pnx export-c` and compiled by the host with its own
 * build (it includes pinax_native.h, which ./nob dist writes beside this header). That file
 * defines one pinax_native. The table is the host's: like an image, it is trusted, and only
 * its hash is checked. It covers the program as it was when exported: its first code_words
 * words of code and its first `words` words, which later loads leave where they are. */
typedef struct pinax_native {
    size_t    struct_size;               /* sizeof(pinax_native) */
    uint64_t  hash;                      /* that code, its words and the build it was exported from */
    pinax_err (*run)(pinax_state *state); /* runs the state's code from where the run stands */
    uint32_t  code_words;                /* how much it covers; both 0: the whole program, */
    uint32_t  words;                     /* whatever its length */
} pinax_native;
/* Runs the state's code through `native` from now on. It may be given before the loads that make
 * the program: it is used from the first run (the code of a load included) at which the
 * program's first code_words and words hash to native->hash, and stays in use after later loads
 * (a session's lines, a module loaded late): their code is interpreted, and a call or a return
 * into the code the table covers goes back to it. A `redefine` of one of its words changes the
 * program under it: it is not used from then on. Results, faults, budget and waiting are those of
 * the interpreter. NULL takes it back. An image or a clone of the state does not carry it.
 * PINAX_ERR_ARGUMENT for a table of another struct_size, or with one of the two counts 0;
 * PINAX_ERR_STATE while a run is not finished. */
PINAX_API pinax_err pinax_native_attach(pinax_state *state, const pinax_native *native);

/* ---- measuring --------------------------------------------------------------------- */

typedef struct pinax_stats {
    size_t   struct_size;
    uint32_t int_slots_peak, str_slots_peak, reserved_peak; /* reserved_peak is 0 (was float_slots_peak) */
    uint32_t region_bytes_peak;
    uint32_t handles_peak;
    uint32_t depth_peak;
    uint64_t instructions;
    size_t   block_bytes_used;
} pinax_stats;
/* A struct_size other than sizeof(pinax_stats) is answered with struct_size 0 and the error text. */
PINAX_API void pinax_stats_get(const pinax_state *state, pinax_stats *out);

#ifdef __cplusplus
}
#endif

#endif /* PINAX_H */
