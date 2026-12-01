// pinax_fs.c - the host module fs (RFC-0060): files and directories by path, and what is in a directory. Written
// against pinax.h; the operating system is reached through the vendored proven. It removes and replaces files, so it is
// registered by a function of its own (pinax_host_register_fs), never by pinax_host_register_all.
#include "pinax_host.h"
#include "pinax_proven.h"

#include "proven/fs.h"
#include "proven/heap.h"

#include <string.h>

enum { FS_NONE, FS_FILE, FS_DIR, FS_OTHER };

static proven_u8str_view_t view_of(pinax_str s) {
    return (proven_u8str_view_t){s.ptr, s.len};
}
// What the operating system refuses, by the codes of the other modules. A path with a zero byte or that is not text
// names no file.
static pinax_err from(proven_err_t err) {
    return err == PROVEN_OK ? PINAX_OK : pinax_err_from_proven(err);
}

#define FS_PATH(name, fn)                                                                          \
    static pinax_err name(pinax_call *call, void *user, const pinax_args *args) {                  \
        (void)call, (void)user;                                                                    \
        return from(fn(proven_heap_allocator(), view_of(args->s[0])));                             \
    }
FS_PATH(fs_remove, proven_fs_remove)
FS_PATH(fs_rmdir, proven_fs_rmdir)
FS_PATH(fs_mkdir, proven_fs_mkdir)
FS_PATH(fs_mkdir_all, proven_fs_mkdir_all)

static pinax_err fs_rename(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    return from(proven_fs_rename(proven_heap_allocator(), view_of(args->s[0]), view_of(args->s[1])));
}
static pinax_err fs_copy(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    return from(proven_fs_copy(proven_heap_allocator(), view_of(args->s[0]), view_of(args->s[1])));
}
// (s str, path str or fail): whole, by a file beside it and a rename: a reader sees the old file or the new one.
static pinax_err fs_write_all(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    const proven_mem_view_t data = {args->s[0].ptr, args->s[0].len};
    return from(proven_fs_write_file_atomic(proven_heap_allocator(), view_of(args->s[1]), data));
}

static int64_t kind_of(proven_fs_type_t type) {
    return type == PROVEN_FS_TYPE_FILE ? FS_FILE : type == PROVEN_FS_TYPE_DIR ? FS_DIR : FS_OTHER;
}
// (path str gives k int): what is there, a link followed; k_none when nothing can be reached there.
static pinax_err fs_kind(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    proven_fs_stat_t   st;
    const proven_err_t err = proven_fs_stat(proven_heap_allocator(), view_of(args->s[0]), &st);
    args->ri[0] = err == PROVEN_OK ? kind_of(st.type) : FS_NONE;
    return PINAX_OK;
}
static pinax_err fs_size(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    proven_fs_stat_t   st;
    const proven_err_t err = proven_fs_stat(proven_heap_allocator(), view_of(args->s[0]), &st);
    if (err != PROVEN_OK)
        return from(err);
    args->ri[0] = (int64_t)st.size;
    return PINAX_OK;
}
static pinax_err fs_mtime_ms(pinax_call *call, void *user, const pinax_args *args) {
    (void)call, (void)user;
    proven_fs_stat_t   st;
    const proven_err_t err = proven_fs_stat(proven_heap_allocator(), view_of(args->s[0]), &st);
    if (err != PROVEN_OK)
        return from(err);
    args->ri[0] = st.modified_at * 1000; // the system's grain here is a second
    return PINAX_OK;
}
#define FS_CONST(name, value)                                                                      \
    static pinax_err name(pinax_call *call, void *user, const pinax_args *args) {                  \
        (void)call, (void)user;                                                                    \
        args->ri[0] = value;                                                                       \
        return PINAX_OK;                                                                           \
    }
FS_CONST(fs_k_none, FS_NONE)
FS_CONST(fs_k_file, FS_FILE)
FS_CONST(fs_k_dir, FS_DIR)
FS_CONST(fs_k_other, FS_OTHER)

// ---- directories --------------------------------------------------------------------------

// An open directory: the entry read last, its name copied (proven's is valid until the next step).
typedef struct {
    proven_fs_dir_t dir;
    size_t          name_len;
    int64_t         kind; // FS_NONE before the first step and after the last
    char            name[1024];
} host_dir;

static uint32_t dir_type(void *user) {
    return (uint32_t)(uintptr_t)user;
}
static void dir_close_object(void *object, void *user) {
    (void)user;
    host_dir *d = object;
    proven_fs_dir_close(&d->dir);
    proven_allocator_t heap = proven_heap_allocator();
    heap.free_fn(heap.ctx, d);
}
static pinax_err fs_open_dir(pinax_call *call, void *user, const pinax_args *args) {
    proven_allocator_t        heap = proven_heap_allocator();
    const proven_result_dir_t opened = proven_fs_dir_open(heap, view_of(args->s[0]));
    if (opened.err != PROVEN_OK)
        return from(opened.err);
    proven_fs_dir_t               dir = opened.value;
    const proven_result_mem_mut_t room = heap.alloc_fn(heap.ctx, sizeof(host_dir), _Alignof(host_dir));
    if (room.err != PROVEN_OK) {
        proven_fs_dir_close(&dir);
        return PINAX_ERR_FULL;
    }
    host_dir *d = (host_dir *)(void *)room.value.ptr;
    d->dir = dir;
    d->name_len = 0;
    d->kind = FS_NONE;
    pinax_handle    handle;
    const pinax_err err = pinax_handle_new(pinax_call_state(call), dir_type(user), d, &handle);
    if (err != PINAX_OK) {
        dir_close_object(d, NULL);
        return err;
    }
    args->ri[0] = (int64_t)handle;
    return PINAX_OK;
}
// (d dir gives more bool or fail): the next entry but "." and "..", in the order the system gives. A name that is not
// text (UTF-8; on Windows UTF-16) is err.format, and the next step goes on after it.
static pinax_err fs_step(pinax_call *call, void *user, const pinax_args *args) {
    host_dir *d = pinax_handle_get(pinax_call_state(call), dir_type(user), (pinax_handle)args->i[0]);
    if (!d)
        return PINAX_ERR_STALE;
    for (;;) {
        proven_fs_dir_entry_t e;
        const proven_err_t    err = proven_fs_dir_next(&d->dir, &e);
        d->name_len = 0;
        d->kind = FS_NONE;
        if (err == PROVEN_ERR_EOF) {
            args->ri[0] = 0;
            return PINAX_OK;
        }
        if (err == PROVEN_ERR_INVALID_ENCODING)
            return PINAX_ERR_FORMAT;
        if (err != PROVEN_OK)
            return from(err);
        if ((e.name.size == 1 && e.name.ptr[0] == '.') || (e.name.size == 2 && e.name.ptr[0] == '.' && e.name.ptr[1] == '.'))
            continue;
        if (e.name.size > sizeof d->name)
            return PINAX_ERR_FULL;
        memcpy(d->name, e.name.ptr, e.name.size);
        d->name_len = e.name.size;
        d->kind = kind_of(e.type);
        args->ri[0] = 1;
        return PINAX_OK;
    }
}
static pinax_err fs_name(pinax_call *call, void *user, const pinax_args *args) {
    host_dir *d = pinax_handle_get(pinax_call_state(call), dir_type(user), (pinax_handle)args->i[0]);
    if (!d)
        return PINAX_ERR_STALE;
    pinax_mem room = {NULL, 0};
    if (d->name_len && !(room = pinax_call_alloc(call, d->name_len)).ptr)
        return PINAX_ERR_FULL;
    if (d->name_len)
        memcpy(room.ptr, d->name, d->name_len);
    args->rs[0] = (pinax_str){room.ptr ? (const unsigned char *)room.ptr : (const unsigned char *)"", d->name_len};
    return PINAX_OK;
}
static pinax_err fs_entry_kind(pinax_call *call, void *user, const pinax_args *args) {
    host_dir *d = pinax_handle_get(pinax_call_state(call), dir_type(user), (pinax_handle)args->i[0]);
    if (!d)
        return PINAX_ERR_STALE;
    args->ri[0] = d->kind;
    return PINAX_OK;
}
static pinax_err fs_close(pinax_call *call, void *user, const pinax_args *args) {
    pinax_state *state = pinax_call_state(call);
    host_dir    *d = pinax_handle_get(state, dir_type(user), (pinax_handle)args->i[0]);
    if (!d)
        return PINAX_ERR_STALE;
    const pinax_err err = pinax_handle_release(state, dir_type(user), (pinax_handle)args->i[0]);
    dir_close_object(d, NULL);
    return err;
}

pinax_err pinax_host_register_fs(pinax_state *state) {
    if (!state)
        return PINAX_ERR_ARGUMENT;
    uint32_t        type;
    const pinax_err err = pinax_handle_type(state, "dir", dir_close_object, NULL, &type);
    if (err != PINAX_OK)
        return err;
    void                *tag = (void *)(uintptr_t)type;
    const pinax_word_def words[] = {
        {"remove", "(path str or fail)", fs_remove, NULL, PINAX_WORD_WRITES},
        {"rename", "(src str, dst str or fail)", fs_rename, NULL, PINAX_WORD_WRITES},
        {"copy", "(src str, dst str or fail)", fs_copy, NULL, PINAX_WORD_READS | PINAX_WORD_WRITES},
        {"mkdir", "(path str or fail)", fs_mkdir, NULL, PINAX_WORD_WRITES},
        {"mkdir_all", "(path str or fail)", fs_mkdir_all, NULL, PINAX_WORD_WRITES},
        {"rmdir", "(path str or fail)", fs_rmdir, NULL, PINAX_WORD_WRITES},
        {"kind", "(path str gives k int)", fs_kind, NULL, PINAX_WORD_READS},
        {"k_none", "(gives k int)", fs_k_none, NULL, PINAX_WORD_PURE},
        {"k_file", "(gives k int)", fs_k_file, NULL, PINAX_WORD_PURE},
        {"k_dir", "(gives k int)", fs_k_dir, NULL, PINAX_WORD_PURE},
        {"k_other", "(gives k int)", fs_k_other, NULL, PINAX_WORD_PURE},
        {"size", "(path str gives n int or fail)", fs_size, NULL, PINAX_WORD_READS},
        {"mtime_ms", "(path str gives ms int or fail)", fs_mtime_ms, NULL, PINAX_WORD_READS},
        {"write_all", "(s str, path str or fail)", fs_write_all, NULL, PINAX_WORD_WRITES},
        {"open_dir", "(path str gives owned dir or fail)", fs_open_dir, tag, PINAX_WORD_READS},
        {"step", "(d dir gives more bool or fail)", fs_step, tag, PINAX_WORD_READS},
        {"name", "(d dir gives s str)", fs_name, tag, PINAX_WORD_READS},
        {"entry_kind", "(d dir gives k int)", fs_entry_kind, tag, PINAX_WORD_READS},
        {"close", "(d owned dir)", fs_close, tag, 0},
    };
    return pinax_register(state, "fs", words, sizeof words / sizeof words[0]);
}
