[한국어](README.ko.md) | **English** — **Pinax v0.43.0** — [Pages](https://rubidus-api.github.io/pinax_lang/) — [pinax.h](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax.h) · [pinax.c](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax.c) · [pinax_native.h](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax_native.h) · [pinax_math.c](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax_math.c) · [ZIP(Windows x64)](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax-0.43.0-win64.zip) · [libpinax.so(Linux x64)](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/libpinax.so.1.43.0) · [Manual PDF(en)](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax-manual-v0.43.0-en.pdf) · [Manual PDF(ko)](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax-manual-v0.43.0-ko.pdf) · [Spec PDF(en)](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax-spec-v0.43.0-en.pdf) · [Spec PDF(ko)](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax-spec-v0.43.0-ko.pdf) · [pinax_more.c](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax_more.c) · [ZIP(en)](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax-manual-v0.43.0-en-html.zip) · [ZIP(ko)](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax-manual-v0.43.0-ko-html.zip) · [ZIP(en)](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax-spec-v0.43.0-en-html.zip) · [ZIP(ko)](https://github.com/rubidus-api/pinax_lang/releases/download/v0.43.0/pinax-spec-v0.43.0-ko-html.zip) · [Playground](https://rubidus-api.github.io/pinax_lang/playground/)

# Pinax

A small, fast scripting language to embed in C programs, with fixed, flat memory.

> **Status: early, and it runs.** Source files compile and run, from the command `pnx` and
> from a C program. The language is not complete, the current release
> is the one in the line above, and the bytecode format carries no promise.
>
> **Moving a script written before 0.31.0:** the syntax changed then (`word` is `def`, no parentheses
> in a signature, `match` for `case`, `break N .`); the old forms are refused with a message that names
> the new one, and `CHANGELOG.md` `[0.31.0]` lists every change.

Pinax is meant to live inside a host program. The host hands it one block of memory,
registers the functions it may call, and runs scripts in it. Every value has a type and a
place decided when a script is loaded, so the interpreter needs no heap, no garbage
collector and no pointers at run time.

## Goals

- **Easy to embed.** One state object, one memory block, no global state. Linking with C
  and calling existing C libraries comes first in the design.
- **Fast integers.** 64-bit integers with defined overflow behaviour and a full set of bit
  operations.
- **Fast strings.** Slicing, splitting and searching produce views, not copies.
- **Fast serialization.** State is flat memory, so it can be saved and restored as it is;
  records are packed and unpacked by code generated from their declaration.
- **Predictable.** Capacities are declared up front and checked at load. Running out of
  room is an error value, not a crash, and there are no collection pauses.
- **Safe to run untrusted code.** No source, and no bytecode the loader accepts, reads or writes outside the memory the
  host gave it; with an instruction budget every run comes back. A wrong program is refused at load or stops with a
  fault, and never brings the host down. The C functions a host registers are the host's own code and outside this
  promise; a script reaches only the procedures the host registered.

## Not goals

Systems programming, garbage collection, general heap allocation, object orientation,
dynamic typing.

## The name

*Pinax* (Greek *pinax*, also used in Latin) is a flat board or writing tablet, and by
extension a catalogue. The language keeps its data flat.

## Stack

Pure C23. The only dependency is a vendored copy of
[proven_c_lib](https://github.com/rubidus-api/proven_c_lib) (MIT) under `vendor/proven/`.
The command `pnx` and the host library also carry [SQLite](https://www.sqlite.org/) (public domain) under
`vendor/sqlite/`, as the host module `sqlite`; the core, the one-file `pinax.c` and the web page do not.

Build with any C23 compiler:

```sh
cc -std=c23 -o nob nob.c
./nob build          # the command pnx and build/native/release/: libpinax.a, libpinax_host.a and
                     # libpinax_sqlite.a, in which only the public names (pinax_) are global
./nob core           # smaller editions: libpinax_core.a (compiler, no optional modules, 484 KB of code) and
                     # libpinax_run.a (runs saved bytecode, 231 KB); libpinax.a is the whole, 1,005 KB.
                     # Any other set of parts: PINAX_WITH=json ./nob core --edition=mid
./nob dist           # build/dist/pinax.h and pinax.c: the whole core as two files
./nob wasm           # build/wasm/pinax.wasm and pinax.mjs, for browsers and node (clang, wasm-ld),
                     # and build/dist/pinax-playground.html: Pinax in a terminal page, opened from disk
```

A first script, `hello.pnx`. Arguments come before the procedure that takes them, and the only
punctuation outside literals is `.` `(` `)` `,`:

```text
use io .

def sum_to last int gives total int do
  0 to total
  1 last 1 add range do to i total i add to total end each
  total
end

args "1 to 100 is " 100 sum_to . cat io.println
```

```sh
build/native/pnx hello.pnx        # 1 to 100 is 5050
```

## Embedding

The host interface is one header, `include/pinax.h`. The host gives the state its memory,
registers the C functions scripts may call, loads source and runs procedures:

```c
#include "pinax.h"
#include <stdio.h>

static pinax_err tenfold(pinax_call *call, void *user, const pinax_args *args) {
    (void)call; (void)user;
    if (args->i[0] > INT64_MAX / 10 || args->i[0] < INT64_MIN / 10)
        return PINAX_ERR_OVERFLOW;              /* as the script's own mul would: a fault */
    args->ri[0] = args->i[0] * 10;
    return PINAX_OK;
}

int main(void) {
    static unsigned char block[1 << 20];
    pinax_config config = {.struct_size = sizeof config, .budget = 100000};
    pinax_state *st;
    if (pinax_open((pinax_mem){block, sizeof block}, &config, &st) != PINAX_OK)
        return 1;

    static const pinax_word_def words[] = {{"tenfold", "(n int gives r int)", tenfold, NULL, 0}};
    pinax_register(st, "calc", words, 1);

    static const char source[] =
        "use calc .\n"
        "def answer n int gives r int do n calc.tenfold 2 add end\n";
    pinax_str text = {(const unsigned char *)source, sizeof source - 1};
    if (pinax_load(st, "main", text, PINAX_LOAD_CODE) != PINAX_OK)
        return 1;

    pinax_word answer;
    pinax_find(st, "answer", "(n int gives r int)", 0, &answer);
    int64_t in = 4, out = 0;
    pinax_args args = {.i = &in, .ri = &out};
    pinax_err err = pinax_run(st, answer, &args);
    /* The budget bounds one slice, not the run: the host owns the stop. Here it allows 100 slices;
       a server would go back to its event loop between two. */
    for (int slices = 1; err == PINAX_SUSPENDED && slices < 100; ++slices)
        err = pinax_resume(st, &args);
    if (err != PINAX_OK) {
        fprintf(stderr, "the script did not finish: error %d\n", (int)err);
        return 1;
    }
    printf("%lld\n", (long long)out);        /* 42 */
    pinax_close(st);
    return 0;
}
```

```sh
cc -std=c99 -Iinclude host.c build/native/release/libpinax.a -lm -o host
```

The three things a host relies on (a block too small is refused, a budget bounds a slice and the run resumes to its result, a
registered C function is called and its failure comes back) are checked on your own compiler and platform by `./nob contract`
(`docs/spec/examples/19-contract.c`). `pnx --stats script.pnx` tells what a script used, to size the block. Measurements against Lua
and LuaJIT are in [`benchmarks/`](benchmarks/).

The state lives entirely inside `block`; Pinax never asks the system for memory. The standard
host modules (`io`, `file`, `clock`, `random`, `env`) are ordinary host procedures in
`src/host/`, linked only by hosts that want them (`libpinax_host.a`; the module `sqlite` is `libpinax_sqlite.a`, whose
SQLite is private, so a host may link its own beside it). The host library also has a
host loop that runs many states on a few threads and channels that carry messages between
them (`src/host/pinax_loop.h`); data that is only read is declared `shared` and lent to many
states at once with `pinax_share`, without a copy; several processes map one file written with
`pinax_share_save` (`pinax_map_file`) and read it together.

## Documentation

- [The Pinax Manual](https://rubidus-api.github.io/pinax_lang/manual/html-en/): the language from the first program to
  embedding it in C, with running and refused examples ([Korean original](https://rubidus-api.github.io/pinax_lang/manual/html-ko/)).
- [The Pinax Standard](docs/spec/md-en/README.md): the definition in numbered clauses: syntax, constraints,
  semantics, faults and every diagnostic ([Korean original](docs/spec/md-ko/README.md)).

Every program they show is in `docs/manual/examples/` and `docs/spec/examples/`, run by `docs/tools/verify-examples.sh`
with its output captured. The Korean editions are the originals; the English editions have the same chapters, clauses
and examples. Read them on the web at <https://rubidus-api.github.io/pinax_lang/>, the standard also as Markdown in
`docs/spec/md-*/` (generated, never edited by hand), or download the PDFs from the release.

## License

MIT. See [LICENSE](LICENSE). The standard in `docs/spec/` is MIT too; the manual in `docs/manual/` is
CC BY-NC-SA 4.0 with its examples under MIT (see `docs/manual/LICENSE-NOTICE.md`).
