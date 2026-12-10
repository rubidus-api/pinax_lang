// pinax_compile.c - the one-pass compiler (RFC-0013 S2): tokens in, a format 0 bytecode
// container out, which then goes through the same loader as hand-written bytecode (J1).
//
// How registers are chosen. The stack effect of every word is static, so each stack position
// has a fixed register: a word's window is its parameters and local variables first, then one
// register per stack position, separately for the I and the S bank. The number of locals is
// only known when the word ends, so code is first written with virtual numbers (a local is its
// number, stack position p is 128 + p) and rewritten once at the end of the word, driven by
// the operand kinds of the instruction table.
//
// Values on the compile-time stack are lazy where that is free: a literal and a read of a
// local are only remembered, and a comparison stays a pending condition so that `if`, `while`
// and `until` can turn it into one compare-and-branch. Everything is put into its register at
// the points where control flow meets.
//
// Working memory comes from the unused tail of the host's block and is given back when the
// load ends (RFC-0013 Q7).
#include "pinax_internal.h"
#include "pinax_lex.h"

// A type is a number. The built-in ones are fixed; declared ones (rows of a table, distinct
// types) are entries of the compiler's type table. The bank a value lives in is part of the
// number, so that it can be asked without the table.
typedef uint16_t tid;
#define TY_SBANK 0x8000u
// TY_STEM and TY_COLL are not values: a stem (lo hi range) and the name of an array or list
// exist only at compile time and are taken by the word that follows.
enum { TY_NONE, TY_INT, TY_BOOL, TY_ERR, TY_STEM, TY_COLL, TY_STR = TY_SBANK | 6, TY_MARK = 7,
       TY_BUF = 8, // a buffer handed to a host word: only in the signatures of host words
       TY_REGEX = TY_SBANK | 9, // a program of rex (RFC-0011): a view of its bytes
       TY_ARGS = TY_SBANK | 10, // the values of `args ... .` (RFC-0049): a view of a block in the region; only a parameter holds one
       TY_FLOAT = 11, // IEEE binary64 (RFC-0056, D0112): its 64 bits in an I-bank slot, like an int to everything that stores it
       TY_FIRST_DECLARED = 16 };
enum { BANK_I, BANK_S, BANK_NONE };
enum { E_SLOT, E_LOCAL, E_CONST, E_COND };
enum { B_IF, B_LOOP, B_ORELSE, B_CASE, B_OF, B_DO,
       B_INLINE, B_IBLOCK }; // RFC-0063: the body of an inline procedure expanded here, and the block given to it
enum {
    STEM_RANGE, STEM_BYTES, STEM_TIMES, STEM_COLL, STEM_WORDS, STEM_ROWS, STEM_STRS,
    STEM_LINES, STEM_SPLIT, STEM_SPLIT_BYTE, // like STEM_WORDS, these take their next piece off the string
    STEM_CHARS, STEM_PTN, // ptn.matches: the string and its pattern, like STEM_SPLIT
    STEM_REX, STEM_RSPLIT, // rex.matches and rex.split: the string and its program
    STEM_CSV, // csv.fields: like STEM_WORDS
    STEM_POOL, // the live rows of a pool, taken slot by slot (RFC-0038)
    STEM_JSON_I, STEM_JSON_M, // json.items, json.members (RFC-0051)
    STEM_SQL, // MODULE.rows of a host module (RFC-0051)
    STEM_TOML, STEM_MD, // toml.items, md.blocks (RFC-0051): open rails of several values, can fail
    STEM_ZIP // two sides walked together (RFC-0050, RFC-0064 I4): c->zip_src, zip_kind, zip_t; a range side keeps its bounds below
};
enum { GK_SCALAR, GK_ARRAY, GK_LIST, GK_BUFFER, GK_INDEX, GK_QUEUE, GK_POOL, GK_TASKS };
enum { L_PLAIN, L_OWNS, L_MOVED }; // what a local holds of a value that must be given exactly once
#define FWD_MARK 0x80000000u // in a call: the number of a forward declaration, patched at the end
#define TY_DISTINCT 0x4000u  // declared by `type`: this plus its number
#define TY_BLOCK 0x2000u     // word (effect): this plus the number of the effect in comp.btypes
#define TY_HANDLE 0x1800u    // a handle type of the host: this plus its number
#define TY_REF 0x1100u       // array T, list T, queue T or buffer (RFC-0018): this plus its number in comp.rtypes
#define TY_REFROW 0x1400u    // a row of a table a reference names: this plus the register of the reference
#define TY_DEC 0x1500u       // dec(N), N 0 to 18 (RFC-0019): this plus N; an int scaled by 10^N
#define TY_NARROW 0x1600u    // u8 u16 u32 u64 i8 i16 i32 (RFC-0025): this plus the width code (PNX_W_*)
#define REF_GLOBAL 0xf00u    // in place of a global's number: the collection a reference names, this plus its
                             // register; emit() puts a GSEL before the instruction (globals stay below it)
#define MAX_NESTED 4         // value blocks inside value blocks
enum { USE_EACH, USE_FOLD, USE_TIMES, USE_COUNT, USE_ANY, USE_ALL, USE_FIRST, USE_EACH_INDEX, USE_MAP, USE_FILTER,
       USE_WITH, USE_BY }; // the last two: rex.with_match and rex.replace_by

#define MAX_STACK 64
#define MAX_PROBE 4 // maps that change the type of an element, nested in the blocks of each other
#define PNX_REX_BUF (16u + 4096u * 8u + 1024u * 32u) // the largest program
#define MAX_BLOCKS 32
#define MAX_DEFERS 16
#define MAX_LOCALS 96
#define MAX_PARAMS 16
#define MAX_MODULES 16
#define MAX_CASE 32
#define MAX_ADAPT 16 // adapters in one rail chain (RFC-0050)
#define MAX_ADREC 32 // adapter records alive at once in a load: the chains being written, not yet taken by their combining word
#define SLOT0 128u // virtual register of stack position 0
#define NONE UINT32_MAX

typedef struct name {
    const uint8_t *text;
    uint32_t       length;
} name;

// Where a block adapter's block begins in the source: it is compiled where the loop reads an element.
typedef struct lpos { uint32_t at, line, line_start; } lpos;
// One adapter of a chain being written: its kind, the register of its N, and for a block adapter where its block begins.
// The records of a chain are consecutive in comp.adrec, from the entry's ad0; the chain's combining word takes them and
// gives the room back, so the room is not paid by every stack entry.
typedef struct adrec { lpos pos; uint8_t kind, reg; } adrec;

typedef struct entry {
    tid     type;
    uint8_t kind;
    uint8_t reg;     // E_LOCAL: the local's register
    uint8_t op, a, b; // E_COND: branch instruction and its two fields (b: register or immediate)
                      // a stem: op is its kind
    bool    hidden;  // an operand of a running block: code cannot reach it
    bool    owned;   // a value that must be given on (RFC-0008 section 5.3), fresh on the stack
    uint8_t src;     // read from this local (its number plus one): lent, or given when it reaches a taker
    uint8_t born;    // a str: the marks made before it (fn.marks then); a mark: its own number
    uint16_t lit;    // pushed by a string literal or const: its constant number plus one
    uint8_t  nad, ad0; // a rail: how many adapters were written after it (RFC-0050) and where its records start in comp.adrec
    int64_t value;   // E_CONST
} entry;

// The names written in a signature. They are wanted while the source that wrote them is
// compiled (to bind inputs, to print the signature); the tables kept for later loads drop them.
typedef struct signames {
    uint8_t n_in;          // the inputs' names come first, then the results'
    name    all[];         // as many as the signature has parameters: taken once, at its exact size
} signames;

typedef struct sig {
    uint8_t n_in, n_out;
    bool    fails, named;
    tid     in[MAX_PARAMS], out[MAX_PARAMS];
    bool    in_owned[MAX_PARAMS], out_owned[MAX_PARAMS];
    signames *names; // NULL: none written, or dropped
} sig;

#if !defined(PINAX_NO_COMPILER)
static name sig_in_name(const sig *s, uint32_t k) {
    return s->names ? s->names->all[k] : (name){0};
}

static name sig_out_name(const sig *s, uint32_t k) {
    return s->names ? s->names->all[s->names->n_in + k] : (name){0};
}

#endif // !PINAX_NO_COMPILER

typedef struct wordsym {
    name     name;
    sig      sig;
    uint32_t entry;
    uint16_t cells[2];
    uint16_t module;   // the source module it was declared in (set when the load is done)
    bool     exported; // visible to other modules as module.name
    uint16_t truncs;   // the list parameters it truncates, directly or through a word it gives them to
    uint16_t writes;   // the collection parameters it changes, directly or through a word it gives them to
    uint8_t  inl;      // RFC-0063: INL_PLAIN, or INL_BLOCK when its last parameter is a block; 0: not inline
    // its text, kept with the names (K2): a head (the names of its inputs, the modules its source opened)
    // and the lines of its body; the body's first token is at inl_at, on line inl_line, which begins at
    // inl_line_start
    name     inl_text;
    uint32_t inl_at, inl_line, inl_line_start;
} wordsym;
enum { INL_PLAIN = 1, INL_BLOCK };

typedef struct local {
    name    name;
    tid     type;
    uint8_t reg;
    uint8_t state; // L_PLAIN, L_OWNS, L_MOVED
    bool    stored; // `to` stored into it after it was made (a loop's element, see end_do)
    uint8_t born;   // as entry.born, for the value it holds
    bool    stale;  // a str made after a mark that was released since: it is not read
    bool    deferred; // its owned value is given by a defer when the block is left: lent only
    uint32_t drec;  // its debug record in fn.dlocals, or NONE
} local;

// defer ... end (RFC-0017 section 3.6): code run where its block is left. The body is read
// again at every place that leaves the block, from its first token.
typedef struct deferred {
    uint32_t at, line, line_start; // where the first token of the body starts
    uint32_t block; // the block it belongs to: n_blocks when it was written (0: the word's body)
} deferred;

// Debug information of a local: the code words of its body where its register holds it.
typedef struct dlocal {
    uint32_t from, to; // `to` is NONE while its scope is open
    uint8_t  reg;
    tid      type;
    name     name;
} dlocal;

// What must agree, or is merged, where paths meet: what a local owns, and when its value was
// made (RFC-0009 section 3.5: a str made after a mark is not used after its release).
typedef struct lstate {
    uint8_t state, born;
    bool    stale;
} lstate;

// The types of the stack at one moment; `hidden` marks the entries that belong to a running
// block and not to the code.
typedef struct shot {
    tid      types[MAX_STACK];
    uint8_t  born[MAX_STACK];
    uint64_t hidden, owned;
    uint8_t  depth;
} shot;

typedef struct block {
    uint8_t  kind;
    uint8_t  depth;      // its place in fn.blocks
    bool     has_else, has_out, targeted;
    name     name;       // loop name
    uint32_t head;       // loop: first instruction
    uint32_t exits;      // chain of jumps to the end
    uint32_t nexts;      // chain of jumps to the next pass (continue, RFC-0049)
    uint32_t else_jump;  // if: the jump taken when the condition is false
    uint32_t locals_mark;
    uint8_t  nloc_mark[2];
    shot     in, out; // the stack when the block began; what a finished branch left
    lstate   owns_in[MAX_LOCALS], owns_out[MAX_LOCALS]; // and the state of the locals then
    uint32_t releases; // fn.releases when the block began
    // case
    uint32_t next_test;   // jump of the last test, taken when no value matched
    uint8_t  subject;
    tid      subject_type;
    bool     has_otherwise;
    uint32_t n_values;
    int64_t  values[MAX_CASE]; // integers, or string constant numbers
    // do block of a combining word
    uint8_t  use, stem, cur, lim, acc, n_hidden;
    uint32_t dst, full;  // map_into, filter_into: the list filled, and the jumps taken when it is full
    uint8_t  fill, room; // ... into an array: the cells written so far, and the array's length
    name     dst_name;
    uint8_t  val, idx;   // first: the register of the element found; each_index: the counter
    uint32_t elem_local; // the named local the element of a range goes to, or NONE
    tid      element;
    tid      acc_type;
    uint32_t floor_mark;
    bool     bare_else;  // or_else without to: the body takes nothing from below its start (RFC-0064 I3)
    name     user;       // the combining word that follows the block
    uint8_t  stride, krev, rtmp; // rail adapters: 0xff when none
    uint32_t stubs;              // a rail that can fail: the jumps taken when its take failed
    bool     fails_rail;
    uint8_t  fl, ft, ft2;
    bool     end_zero;           // the failure code that ends the walk is 0 (json); not_found for toml and md        // ... a flag and two temporaries of the end of its loop
} block;

typedef struct vec {
    void    *ptr;
    uint32_t n, cap;
} vec;

// One body being compiled: a word, or the code outside definitions.
typedef struct fn {
    entry    stack[MAX_STACK];
    uint32_t depth;
    // The blocks open here, by depth. A record is taken from the working memory the first time a
    // block is open at that depth and kept for the next ones: a body pays for the nesting it has,
    // not for the deepest nesting allowed (and the records never move).
    block   *blocks[MAX_BLOCKS];
    uint32_t n_blocks;
    local    locals[MAX_LOCALS];
    uint32_t n_locals;
    uint8_t  nloc[2], maxloc[2], maxslot[2];
    uint32_t floor; // stack entries below this belong to a running block
    uint8_t  marks; // the marks made so far, in the order of the source (entry.born)
    uint32_t releases; // the releases compiled so far
    bool     dead; // the code here cannot be reached
    bool     second_due; // the next word emitted is the second word of an instruction
    sig      own_sig; // a value block keeps its effect here
    vec      code; // of uint32_t
    vec      lines; // of uint32_t: the source line of each code word
    vec      dlocals; // of dlocal
    uint32_t start, last_check;
    deferred defers[MAX_DEFERS];
    uint32_t n_defers;
    // The call just emitted, when what it gives is what this word gives: a return right after
    // it becomes a tail call, which reuses the window (RFC-0001 section 5.1).
    uint32_t tail_at, tail_word, tail_base[2], tail_in[2], tail_depth;
    uint32_t def_at; // instruction that just wrote def_reg, for retargeting a store
    uint8_t  def_reg, def_bank;
    bool     is_top;
    bool     bare; // a block value with no signature (RFC-0033): a short stack says how to give a word
    const sig *sig;
    // RFC-0063: the locals a name finds are those from `vis` on and those a block's list names (`cap`); of
    // these, `ro` are only read, and `used` are the listed ones read or stored so far
    uint32_t vis;
    uint64_t cap[2], ro[2], used[2];
} fn;

typedef struct constant {
    name     name;
    tid      type;
    int64_t  value; // integer, or the string constant number
    uint16_t module;   // the source module it was declared in (set when the load is done)
    bool     exported; // visible to other modules as module.name
} constant;

typedef struct globalsym {
    name     name;
    tid      type;     // of the scalar, or of one cell; for a table of records, its row type
    uint8_t  kind;
    uint8_t  strcap;   // cells are str(N): N. Stored as rows of one length byte and N bytes
    bool     forward;  // announced by `forward`, not declared yet
    bool     bound;    // `bound`: the host gives the storage with pinax_bind()
    bool     shared;   // `shared`: another state's storage, given by pinax_share(); nothing writes it
    bool     work;     // the work area of the sorts (RFC-0030): an array no source names
    bool     sorts_refs; // of a work area: the program sorts a collection a parameter names
    uint32_t capacity; // cells of an array or list
    uint32_t record;   // NONE, or the record a table holds
    uint32_t rows;     // rows written by `row` items so far
    uint32_t table, key; // an index: its table (a global) and its key field (in comp.fields)
    uint64_t turns;      // a set of tasks: its turn limit, 0 for none (RFC-0029 P-L3)
    uint16_t module;   // the source module it was declared in (set when the load is done)
    bool     exported; // visible to other modules as module.name
} globalsym;

// A field of a record: where it lies and how it is read. `extra` is the width code, or the
// capacity N of a str(N).
typedef struct field {
    name     name;
    tid      type;
    uint16_t offset;
    uint8_t  extra;
    bool     is_str;
    bool     varint; // packed as a varint (RFC-0009 section 4.4); held as 64 bits
} field;

typedef struct record {
    name     name;
    uint32_t first, count; // its fields in comp.fields
    uint32_t size;
    uint16_t module;   // the source module it was declared in (set when the load is done)
    bool     exported; // visible to other modules as module.name
    bool     big_endian; // packed big-endian (only bytes.pack and unpack; memory stays as it is)
} record;

// extern NAME ( effect ) from "lib" : a C function the host's resolver gave
typedef struct externsym {
    name     name;
    uint32_t host; // its host word, in state->hosts
    uint16_t module;
    bool     exported;
} externsym;

// forward word NAME ( effect ) : a word called before it is defined
typedef struct fwd {
    name     name;
    sig      sig;
    uint32_t index; // its word number once defined, NONE before
    bool     exported;
} fwd;

// type NAME base : the same representation, another type
typedef struct dtype {
    name name;
    tid  base;
    bool alias;        // type NAME proc ... end: the name stands for a block type, not a type of its own (RFC-0049)
    uint16_t module;   // the source module it was declared in (set when the load is done)
    bool     exported; // visible to other modules as module.name
} dtype;

// A reference to a collection (RFC-0018): its kind and what its cells hold. One type per kind
// and contents.
typedef struct rtype {
    uint8_t  kind;   // GK_ARRAY, GK_LIST, GK_QUEUE, GK_BUFFER, GK_POOL, GK_INDEX (RFC-0065)
    uint8_t  strcap; // cells of str(N): N; of an index, the place of its table among the parameters
    tid      cell;   // TY_INT, TY_BOOL, TY_ERR, TY_STR or a row type; TY_NONE for records and buffers; of an
                     // index, its key field, counted from the record's first (the size stays: images, D0140)
    uint32_t record; // NONE, or the record a row holds
} rtype;

// The finished code of a value block, kept until the word around it has been stored: words lie
// in the container in the order of their numbers.
typedef struct pending_code {
    uint32_t  word, n;
    uint32_t *code, *lines;
} pending_code;

// A `truncate` of a list (RFC-0017 section 3.2): nothing may keep a row of that list. A list given
// to a list parameter (RFC-0018) is a site too, when that word truncates the parameter.
typedef struct trunc_site {
    uint32_t global, line, column;
    uint32_t word, param; // NONE: truncated here (param 1: given to a procedure value); else the word called and its parameter
} trunc_site;

// A word gives its collection parameter to a parameter of another word: if that one truncates
// or changes it, so does it.
typedef struct trunc_edge {
    uint32_t word, param, callee, callee_param;
} trunc_edge;

// Entries of a table by name (name_first), once the table is long: a source of many names would
// otherwise cost the square of its length to compile. `slot` holds entry numbers (NONE: empty), a
// power of two of them, at least twice the entries; the first `n` entries are in it. The state
// keeps the index with its table (RFC-0026). slot[cap] counts the slots filled: a load that failed
// may have left slots for entries that are gone, which are only candidates (a lookup compares the
// name and the range), and the index is made again once the filled slots reach half of it.
typedef struct nindex {
    uint32_t *slot;
    uint32_t  cap, n;
} nindex;

static size_t index_bytes(uint32_t cap) {
    return cap ? ((size_t)cap + 2) * sizeof(uint32_t) : 0; // the count, and a word to keep 8-byte sizes
}

#if !defined(PINAX_NO_COMPILER)
// RFC-0063 K2. The module names a body is read with: those of the source that defined it.
typedef struct modview {
    name     modules[MAX_MODULES], module_real[MAX_MODULES];
    uint32_t n_modules;
    uint8_t  n_search, search[16];
    uint16_t module;
    bool     foreign;
} modview;

// RFC-0063 part A. A block written at the call of an inline procedure: where it is, and what its list names
// of the locals the call sees.
#define MAX_INL 8    // inline procedures expanded inside one another
#define MAX_CAPS 16  // names in the list of a block
typedef struct iblock {
    pnx_lexer lx;
    pnx_token tok;          // its first token after the list
    uint32_t  line, column; // its do
    uint8_t   n_cap;
    uint8_t   cap_local[MAX_CAPS];
    bool      cap_store[MAX_CAPS];
} iblock;

// An expansion going on: the body of an inline procedure (IN_BODY) or the block given to it (IN_BLOCK),
// compiled into the body `f` of the procedure that calls it.
enum { IN_BODY = 1, IN_BLOCK };
typedef struct inl_ctx {
    fn       *f;
    uint8_t   kind;
    uint32_t  word;      // the inline procedure
    uint32_t  mark;      // f->n_blocks with its marker open: its defers are those of blocks from here
    uint32_t  floor;     // its stack begins here
    uint32_t  ok, failed; // jumps to its end and to its failure
    uint8_t   err_reg;   // where the number of its failure waits
    bool      out_set;   // `out` holds the stack at its end, as the first way there left it
    shot      out;
    bool      fail_set;  // the locals of the code around it, merged over the ways to its end and to its failure
    lstate    ok_owns[MAX_LOCALS], fail_owns[MAX_LOCALS];
    sig       s;         // the procedure's signature, or the block's effect
    name      block_name; // IN_BODY: its block parameter
    iblock   *blk;        // IN_BODY: the block written at the call
    uint32_t  call_line, call_column;
    // what it changed, given back when it ends
    bool      mods_saved; // and the module names, in c->mviews at its number
    bool      see_was;    // see lists the lines of the code around it, not those inside it
    uint32_t  floor_was, vis_was, line_was;
    uint64_t  cap_was[2], ro_was[2], used_was[2];
} inl_ctx;

typedef struct comp {
    pinax_state *st;
    const char  *file;
    pnx_lexer    lexer, *lx;
    pnx_token    tok;
    uint8_t     *arena, *arena_end;
    fn          *f, *word_fn, *top_fn;
    vec          words;    // wordsym
    vec          imports;  // uint32_t: index into st->hosts
    vec          iconst;   // int64_t: those of this load (the program's lie below base_iconst)
    vec          sconst;   // pnx_sconst: those of this load, numbered on from base_sconst
    vec          strbytes; // uint8_t: those of this load, at offsets from base_strbytes on
    uint32_t     base_iconst, base_sconst, base_strbytes; // what the program holds already, read in place
    vec          errs;      // pnx_sconst: the names of the failure codes this load declares (RFC-0037)
    uint32_t     base_errs; // the codes declared before: this load's first is PNX_ERR_DECLARED + base_errs
    vec          consts;   // constant
    vec          globals;  // globalsym
    vec          records;  // record
    vec          fields;   // field
    vec          fwds;     // fwd
    vec          btypes;   // sig: the effects that are block types
    vec          rtypes;   // rtype: the reference types
    globalsym    refsym[4]; // what a reference names, as a global's table entry (gsym)
    uint32_t     refsym_next;
    vec          pending;  // pending_code: value blocks compiled inside the body now being compiled
    fn          *block_fn[MAX_NESTED];
    uint32_t     nested;   // value blocks open
    uint32_t     cats;     // cat ( ... ) open: each is a call of do_cat on the C stack
    uint32_t     sigs;     // block types inside the signature being read, the same for parse_sig
    nindex       ix_words, ix_fwds, ix_consts, ix_globals, ix_records, ix_externs, ix_dtypes; // by name
    uint32_t     def_index; // the word a definition just made
    // Several loads make one program (RFC-0014). What earlier loads declared lies below these
    // counts and belongs to other modules: a bare name finds only what lies above them.
    struct counts {
        uint32_t words, consts, globals, records, dtypes, externs;
    } base;
    uint32_t     sym_base[PNX_SYM_TABLES]; // the entries of each kept table before this load
    vec          externs;   // externsym
    // pinax_eval(): every line belongs to one module, the session, so a line sees what the
    // lines before it declared and the modules they opened
    bool         eval;
    bool         unfinished; // the text ended inside a definition or a block: more is to come
    bool         see;        // list the stack after every line of the definitions that follow
    uint32_t     see_line;
    fn          *trace_f;
    uint32_t     trace_line; // the line the last TRACE instruction named
    sig          eval_sig;   // the line as a word: the session stack before it and after it (RFC-0040 part A)
    bool         cleared;    // the line began with the tool word `clear`: it starts from an empty stack
    // set_order (io, str): the modules a bare name is looked for in, after the source's own names
    // and the core, left to right (RFC-0040 part C); numbers into modules[]
    uint8_t      n_search, search[16];
    // redefine word NAME ... : the session's word that is replaced and the new word whose code
    // takes its place (RFC-0006 S11); NONE when the text redefines nothing
    uint32_t     redefine_old, redefine_new;
    bool         redefining; // `redefine` stands before the definition being read
    bool         new_def;    // the definition being read is `def` (RFC-0049): open signature, body after `do`
    bool         renames;    // the redefinition has another signature: the old word keeps its code and
                             // its callers, under a name that begins with "(" (RFC-0040 part D)
    name         old_name;   // the session word's name, while its new definition is read
    bool         in_extern; // a signature of an extern is being read: cstr is a type there
    bool         in_host;   // a signature of a host word is being read: buffer is a type there
    bool         drop_names; // the names in the signature being read are not wanted
    uint32_t     cstr_mask; // and these of its inputs were written cstr
    uint16_t     module;    // the number of the module being compiled
    vec          srcmods;   // name: the modules loaded so far, this one last
    bool         exporting; // `export` stands before the item being compiled
    uint32_t     path_global; // to module.name : the global the path names, for store_local
    bool         took_guard;  // the store just compiled took the guard after it (RFC-0032)
    bool         bare_block;  // the block value about to be compiled has no signature (RFC-0033)
    uint32_t     sort_need;   // the most cells a sort of this load orders, of a collection it names
    bool         sort_refs;   // a sort of this load orders a collection a parameter names
    vec          truncs;    // trunc_site: lists cut back by truncate, checked when the source is read
    vec          tedges;    // trunc_edge
    vec          lends;     // trunc_site: shared collections given to collection parameters, which must only read them
    vec          dtypes;   // dtype
    vec          localrecs; // pnx_localrec: the locals of the words of this load
    uint8_t     *rx_buf;    // where rx compiles a constant pattern, PNX_REX_BUF bytes
    bool         data_only; // PINAX_LOAD_DATA: declarations, literals, stores and rows only
    bool         sink;      // the word being compiled may take an owned value off the stack
    pnx_lexer    scan_after; // scan_user: the lexer just after the word that follows the block's end
    adrec adrec[MAX_ADREC]; // the adapters of the chains being written (RFC-0050)
    uint32_t     n_adrec;
    uint8_t      ab_n, ab_kind[MAX_ADAPT], ab_idx[MAX_ADAPT]; // the block adapters of the rail stem_begin took: kind, and the register of N
    uint32_t     expr_line, expr_column; // where the last constant expression began (RFC-0057)
    fn          *ad_fn;                                       // the body whose adapter block is being compiled (break and continue do not leave it)
    uint32_t     ad_floor;                                    // ... the blocks below this number enclose it
    lpos         ab_pos[MAX_ADAPT];                           // ... and where the block of each begins
    uint32_t     sql_host;   // MODULE.rows: the host word step
    uint8_t      json_path;  // json.items_at: the slot of the path
    bool         json_has_path;
    uint8_t      el_n;      // the values an element of the rail has, and their types (RFC-0051)
    tid          el_t[3];
    uint16_t     zip_src[2];  // zip (RFC-0050, RFC-0064 I4): each side's collection, its kind (ZS_...), the type of its
    uint8_t      zip_kind[2]; // values, and for a range the register of its first value
    tid          zip_t[2];
    uint8_t      zip_lo[2];
    bool         ad_ok;     // the caller of stem_begin takes adapters (RFC-0050)
    bool         ad_any;    // ... and the rail had some: the registers below tell what they made
    uint8_t      ad_stride, ad_krev, ad_tmp; // a step's stride, the K of a reversed rail (index = K - cur), a place for that index
    uint8_t      loop_stride; // for loop_back: the register to add to cur, plus one; 0: none
    bool         pool_each; // the stem about to begin is walked by each, which may walk a pool
    tid          walk_t;     // stem_begin: the type the rail walks; the element's type after the maps may differ (RFC-0064 I4)
    name         probe_name; // the name the final block gives the element, seen by a map's block (the probe sees it too)
    name         probe_acc;  // ... and the name fold gives its accumulator, which lies below the rail
    bool         in_defer;  // the body of a defer is being read
    bool         leaving;
    uint32_t     probe_local;           // map_probe: the local standing for the final block's name (NONE: none)
    uint8_t      n_probe;               // map_probe: the probes running, and the copies they keep
    struct probe_save *probe[MAX_PROBE];   // the defers run because the word fails: the stack below them is dropped (RFC-0035)
    name         modules[MAX_MODULES]; // the names the source writes: `use rex as rx` opens rx
    name         module_real[MAX_MODULES]; // and the modules they stand for
    uint32_t     n_modules;
    pinax_err    err;
    const char  *message;
    uint32_t     line, column;
    char         note[112]; // a message made for this error (one that names something); as st->where
    // RFC-0063 part A
    inl_ctx     *ictx;       // MAX_INL * 2, taken from the working memory when first needed
    uint32_t     n_ictx;
    bool         inlining;   // `inline` stands before the definition being read
    bool         inline_sig; // the signature of an inline definition is read: `block ... end` is a type there
    uint32_t     inl_blocks; // ... and these of its inputs were written so
    uint32_t     inl_def;    // the inline procedure whose body is being checked, or NONE
    uint32_t     inl_line;   // the line the code being written is recorded under (D1); 0: the token's own
    bool         foreign;    // the body of another module's inline procedure is read: names are that module's
    struct modview *mviews;  // MAX_INL * 2: the module names of the code around each expansion
} comp;

// ---- errors and memory ------------------------------------------------------------------

static void inline_error_place(comp *c);

static bool error_at(comp *c, pinax_err err, uint32_t line, uint32_t column, const char *message) {
    if (c->err == PINAX_OK) {
        if (err == PINAX_ERR_SYNTAX && c->tok.kind == PNX_T_END)
            c->unfinished = true; // the text ran out; pinax_eval() says so
        c->err = err;
        c->message = message;
        c->line = line;
        c->column = column;
        inline_error_place(c); // found in the body of an inline procedure: told at its call (RFC-0063)
    }
    return false;
}

static bool error(comp *c, pinax_err err, const char *message) {
    return error_at(c, err, c->tok.line, c->tok.column, message);
}

static bool syntax(comp *c, const char *message) {
    return error(c, PINAX_ERR_SYNTAX, message);
}

static bool type_error(comp *c, const char *message) {
    return error(c, PINAX_ERR_TYPE, message);
}
static bool name_due(comp *c, const char *message);
static bool language_name(name n);
static bool language_taken(comp *c, pinax_err err, name n);

static void *arena_alloc(comp *c, size_t bytes) {
    bytes = (bytes + 7u) & ~(size_t)7u;
    if (bytes > (size_t)(c->arena_end - c->arena)) {
        c->st->needed = c->st->block_len + bytes; // a lower bound of what would have been enough
        error(c, PINAX_ERR_NO_ROOM, "the block is too small to compile this source");
        return NULL;
    }
    void *p = c->arena;
    c->arena += bytes;
    __builtin_memset(p, 0, bytes);
    return p;
}

// Room for one more element; the old storage is left behind in the arena.
static bool vec_own(comp *c, vec *v, size_t elem, unsigned table);

static void *vec_push(comp *c, vec *v, size_t elem) {
    if (v->n == v->cap) {
        const uint32_t cap = v->cap ? v->cap * 2 : 32;
        void *p = arena_alloc(c, (size_t)cap * elem);
        if (!p)
            return NULL;
        if (v->n)
            __builtin_memcpy(p, v->ptr, (size_t)v->n * elem);
        v->ptr = p;
        v->cap = cap;
    }
    uint8_t *slot = (uint8_t *)v->ptr + (size_t)v->n++ * elem;
    __builtin_memset(slot, 0, elem); // a kept table's spare room may hold what a failed load wrote
    return slot;
}

// ---- tokens -------------------------------------------------------------------------------

static bool advance(comp *c) {
    if (!pnx_lex_next(c->lx, &c->tok))
        return error_at(c, PINAX_ERR_SYNTAX, c->lx->error_line, c->lx->error_column, c->lx->error);
    return true;
}

static bool is_word(const comp *c, pnx_word_id word) {
    return c->tok.kind == PNX_T_RESERVED && c->tok.word == word;
}

static name tok_name(const comp *c) {
    return (name){c->lx->source + c->tok.start, c->tok.length};
}

// A path that names `word` of some module: "str.join_into", or the same under another name.
static bool ends_with_word(name n, const char *word) {
    const size_t len = __builtin_strlen(word);
    return n.length > len && n.text[n.length - len - 1] == '.' && __builtin_memcmp(n.text + n.length - len, word, len) == 0;
}

static bool name_eq(name a, name b) {
    return a.length == b.length && __builtin_memcmp(a.text, b.text, a.length) == 0;
}

static uint32_t name_hash(name n) {
    uint32_t h = 2166136261u;
    for (uint32_t k = 0; k < n.length; ++k)
        h = (h ^ ((const uint8_t *)n.text)[k]) * 16777619u;
    return h;
}

// Puts the entries of `v` (each `size` bytes, its name first) added since the last time into `ix`,
// making it anew in the working memory when it is too small. A name does not change once its entry
// is in the table, and no table gets shorter while a source compiles. False when there is no room:
// the table is then looked through entry by entry.
static bool nindex_fill(comp *c, nindex *ix, const vec *v, size_t size) {
    if (ix->n > v->n)
        ix->n = v->n;
    const uint64_t filled = ix->cap ? ix->slot[ix->cap] : 0;
    if (!ix->cap || (filled + v->n - ix->n) * 2u > ix->cap) {
        uint32_t cap = 256;
        while (cap < v->n * 4u)
            cap *= 2;
        const size_t bytes = index_bytes(cap);
        if (bytes > (size_t)(c->arena_end - c->arena))
            return false;
        ix->slot = (uint32_t *)(void *)c->arena;
        c->arena += bytes;
        __builtin_memset(ix->slot, 0xff, (size_t)cap * sizeof(uint32_t));
        ix->slot[cap] = ix->slot[cap + 1] = 0;
        ix->cap = cap;
        ix->n = 0;
    }
    for (; ix->n < v->n; ++ix->n) {
        uint32_t at = name_hash(*(const name *)(const void *)((const uint8_t *)v->ptr + (size_t)ix->n * size)) & (ix->cap - 1);
        while (ix->slot[at] != 0xffffffffu)
            at = (at + 1) & (ix->cap - 1);
        ix->slot[at] = ix->n;
        ++ix->slot[ix->cap];
    }
    return true;
}

typedef bool name_ok(const comp *c, const void *entry, uint32_t k, uint32_t arg);

// The first entry of `v` from `from` up to `to` that is named `n` and that `ok` takes; NONE when
// there is none. The same answer whether the index is used or not. (The index is a cache: a lookup
// through a const comp fills it too.)
static uint32_t name_first(const comp *cc, nindex *ix, const vec *v, size_t size, name n, uint32_t from, uint32_t to,
                           name_ok *ok, uint32_t arg) {
    comp *c = (comp *)cc;
    const uint8_t *all = v->ptr;
#define ENTRY(k) ((const void *)(all + (size_t)(k) * size))
    if (v->n >= 64 && nindex_fill(c, ix, v, size)) {
        uint32_t best = 0xffffffffu;
        for (uint32_t at = name_hash(n) & (ix->cap - 1); ix->slot[at] != 0xffffffffu; at = (at + 1) & (ix->cap - 1)) {
            const uint32_t k = ix->slot[at];
            if (k >= from && k < to && k < best && name_eq(*(const name *)ENTRY(k), n) && (!ok || ok(c, ENTRY(k), k, arg)))
                best = k;
        }
        return best;
    }
    for (uint32_t k = from; k < to; ++k) {
        if (name_eq(*(const name *)ENTRY(k), n) && (!ok || ok(c, ENTRY(k), k, arg)))
            return k;
    }
#undef ENTRY
    return 0xffffffffu;
}

static bool source_used(const comp *c, uint32_t m);

// What the lookups take. _own: an entry of this source, or of the session's earlier lines in
// this module. _from: one that module `arg` exports, or any module in use when arg is NONE.
#define NAME_OK(T, table)                                                                          \
    static bool T##_own(const comp *c, const void *e, uint32_t k, uint32_t arg) {                  \
        (void)arg; /* in another module's inline body, only that module's own (RFC-0063) */      \
        return c->foreign ? k < c->base.table && ((const T *)e)->module == c->module               \
                          : k >= c->base.table || ((const T *)e)->module == c->module;             \
    }                                                                                              \
    static bool T##_from(const comp *c, const void *e, uint32_t k, uint32_t arg) {                 \
        (void)k;                                                                                   \
        const T *x = e;                                                                            \
        return x->exported && (arg == 0xffffffffu ? source_used(c, x->module) : x->module == arg); \
    }
NAME_OK(wordsym, words)
NAME_OK(constant, consts)
NAME_OK(globalsym, globals)
NAME_OK(record, records)
NAME_OK(externsym, externs)
NAME_OK(dtype, dtypes)
#undef NAME_OK

static bool table_from(const comp *c, const void *e, uint32_t k, uint32_t arg) { // a table of records, exported
    const globalsym *g = e;
    return g->kind != GK_SCALAR && g->record != NONE && globalsym_from(c, e, k, arg);
}

static bool name_is(name a, const char *text) {
    const size_t n = __builtin_strlen(text);
    return a.length == n && __builtin_memcmp(a.text, text, n) == 0;
}

static name cname(const char *text) {
    return (name){(const uint8_t *)text, (uint32_t)__builtin_strlen(text)};
}

// ---- types and signatures ---------------------------------------------------------------

static int bank_of(tid type) {
    return type == TY_STEM || type == TY_COLL ? BANK_NONE : (type & TY_SBANK) ? BANK_S : BANK_I;
}

// The row type of the table that is global `index`.
static tid row_type(uint32_t index) {
    return (tid)(TY_FIRST_DECLARED + index);
}

static bool is_row(tid type) {
    return (type >= TY_FIRST_DECLARED && type < TY_FIRST_DECLARED + REF_GLOBAL) ||
           (type >= TY_REFROW && type < TY_REFROW + 0x100u);
}

// The table a row type belongs to: a global, or (from REF_GLOBAL up) the one a reference names.
static uint32_t row_global(tid type) {
    return type >= TY_REFROW ? REF_GLOBAL + (type - TY_REFROW) : (uint32_t)(type - TY_FIRST_DECLARED);
}

static bool is_dec(tid type) {
    return type >= TY_DEC && type <= TY_DEC + 18u;
}

static bool is_ref(tid type) {
    return type >= TY_REF && type < TY_REF + 0x300u;
}

static bool is_handle(tid type) {
    return type >= TY_HANDLE && type < TY_BLOCK;
}

static bool is_block(tid type) {
    return type >= TY_BLOCK && type < TY_DISTINCT;
}

// The type a distinct type is made of; any other type is its own base.
static tid base_of(const comp *c, tid type) {
    if (is_dec(type)) // a dec is an int with a scale: like a type declared over int
        return TY_INT;
    if ((type & ~TY_SBANK) >= TY_DISTINCT && (type & ~TY_SBANK) - TY_DISTINCT < c->dtypes.n)
        return ((const dtype *)c->dtypes.ptr + ((type & ~TY_SBANK) - TY_DISTINCT))->base;
    return type;
}

static uint32_t find_global(const comp *c, name n);

// ---- the narrow integer types (RFC-0025) --------------------------------------------------
//
// u8 u16 u32 u64 i8 i16 i32 are value types over the I bank: a value is held extended in 64
// bits (a u64 as its bits), the type exists at load only. They are their own base: nothing
// treats one as an int, so every word that does not know them refuses them.
static bool is_narrow(tid type) {
    return type >= TY_NARROW && type < TY_NARROW + PNX_W_COUNT;
}
static const char *const narrow_names[PNX_W_COUNT] = {"u8", "u16", "u32", "u64", "i8", "i16", "i32"};
// The width code of a narrow type, or of a type declared over one; NONE for every other type.
static uint32_t narrow_width(const comp *c, tid type) {
    const tid b = base_of(c, type);
    return is_narrow(b) ? b - TY_NARROW : NONE;
}
static bool narrow_name(name n, uint32_t *width) {
    for (uint32_t k = 0; k < PNX_W_COUNT; ++k) {
        if (name_is(n, narrow_names[k])) {
            *width = k;
            return true;
        }
    }
    return false;
}
// low_u8 ... low_i32: the low bits of a value (no low_u64: every value has 64)
static bool low_name(name n, uint32_t *width) {
    if (n.length < 5 || __builtin_memcmp(n.text, "low_", 4) != 0)
        return false;
    const name rest = {n.text + 4, n.length - 4};
    return narrow_name(rest, width) && *width != PNX_W_64;
}
static uint32_t pnx_width_bytes_of(uint32_t width) {
    return width == PNX_W_U8 || width == PNX_W_I8 ? 1 : width == PNX_W_U16 || width == PNX_W_I16 ? 2
         : width == PNX_W_U32 || width == PNX_W_I32 ? 4 : 8;
}
// 'A' is a u8, U'x' a u32 (RFC-0025): the source says which
static tid char_type(const comp *c, const pnx_token *t) {
    return (tid)(TY_NARROW + (c->lx->source[t->start] == 'U' ? PNX_W_U32 : PNX_W_U8));
}
static uint32_t unsigned_width(uint32_t width) {
    return width == PNX_W_I8 ? PNX_W_U8 : width == PNX_W_I16 ? PNX_W_U16 : width == PNX_W_I32 ? PNX_W_U32 : width;
}
static int64_t width_min(uint32_t width) {
    return width == PNX_W_I8 ? INT8_MIN : width == PNX_W_I16 ? INT16_MIN : width == PNX_W_I32 ? INT32_MIN : 0;
}
static int64_t width_max(uint32_t width) {
    switch (width) {
    case PNX_W_U8: return UINT8_MAX;
    case PNX_W_U16: return UINT16_MAX;
    case PNX_W_U32: return UINT32_MAX;
    case PNX_W_I8: return INT8_MAX;
    case PNX_W_I16: return INT16_MAX;
    case PNX_W_I32: return INT32_MAX;
    default: return INT64_MAX; // u64: the top half is held as a negative pattern
    }
}
// Whether a constant (from an int, or from the narrow type `from`) is a value of width `to`.
static bool const_fits(int64_t value, uint32_t from, uint32_t to) {
    if (from == PNX_W_64 && value < 0) // 2^63 and above: outside every narrower type
        return false;
    if (to == PNX_W_64)
        return value >= 0;
    return value >= width_min(to) && value <= width_max(to);
}
static int64_t wrap_width(int64_t v, uint32_t width) {
    switch (width) {
    case PNX_W_U8: return (uint8_t)v;
    case PNX_W_U16: return (uint16_t)v;
    case PNX_W_U32: return (uint32_t)v;
    case PNX_W_I8: return (int8_t)(uint8_t)v;
    case PNX_W_I16: return (int16_t)(uint16_t)v;
    case PNX_W_I32: return (int32_t)(uint32_t)v;
    default: return v;
    }
}
// Every value of width `from` is a value of width `to`: no check is needed.
static bool always_fits(uint32_t from, uint32_t to) {
    if (from == NONE || from == PNX_W_64)
        return false;
    if (to == PNX_W_64)
        return from < PNX_W_I8; // an unsigned value is a u64
    return width_min(to) <= width_min(from) && width_max(from) <= width_max(to);
}

static const local *ref_local(const comp *c, uint32_t reg);
static local       *find_local(fn *f, name n);
// RFC-0063 part A (pinax_compile_inline.h)
static bool     local_ro(const fn *f, const local *l);
static inl_ctx *active_ctx(comp *c);
static uint32_t inline_named(comp *c, name n);
static bool     inline_block_call(comp *c, uint32_t index);
static bool     inline_expand(comp *c, uint32_t index, iblock *blk, uint32_t line, uint32_t column);
static bool     inline_block(comp *c, inl_ctx *body);
static bool     inline_return(comp *c, inl_ctx *x);
static bool     inline_fail(comp *c, inl_ctx *x, uint32_t reg, bool getfail);

static const char *const dec_names[19] = {"dec(0)",  "dec(1)",  "dec(2)",  "dec(3)",  "dec(4)",  "dec(5)",  "dec(6)",
                                           "dec(7)",  "dec(8)",  "dec(9)",  "dec(10)", "dec(11)", "dec(12)", "dec(13)",
                                           "dec(14)", "dec(15)", "dec(16)", "dec(17)", "dec(18)"};

// The int a number type is made of: int, dec(N), and the types declared over them.
static tid base_of(const comp *c, tid type);
static tid num_base(const comp *c, tid type) {
    const tid b = base_of(c, type);
    return is_dec(b) ? TY_INT : b;
}

static name type_name(const comp *c, tid type) {
    if (is_dec(type))
        return cname(dec_names[type - TY_DEC]);
    if (is_narrow(type))
        return cname(narrow_names[type - TY_NARROW]);
    if (is_ref(type)) {
        const uint8_t kind = ((const rtype *)c->rtypes.ptr + (type - TY_REF))->kind;
        return cname(kind == GK_ARRAY ? "array" : kind == GK_LIST ? "list" : kind == GK_QUEUE ? "queue"
                   : kind == GK_POOL ? "pool" : kind == GK_INDEX ? "index" : "buffer");
    }
    if (type >= TY_REFROW && is_row(type)) { // a row of the table a parameter names: the parameter's name
        const local *l = ref_local(c, type - TY_REFROW);
        return l ? l->name : cname("row");
    }
    if (is_row(type))
        return ((const globalsym *)c->globals.ptr + (type - TY_FIRST_DECLARED))->name;
    if (is_handle(type))
        return cname(c->st->handle_types[type - TY_HANDLE].name);
    if (base_of(c, type) != type)
        return ((const dtype *)c->dtypes.ptr + ((type & ~TY_SBANK) - TY_DISTINCT))->name;
    return cname(type == TY_INT ? "int" : type == TY_FLOAT ? "float" : type == TY_BOOL ? "bool" : type == TY_ERR ? "err" : type == TY_MARK ? "mark"
                 : type == TY_BUF ? "buffer" : type == TY_REGEX ? "regex" : type == TY_ARGS ? "args" : "str");
}

static tid basic_type(name n) {
    uint32_t width;
    if (name_is(n, "int"))
        return TY_INT;
    if (narrow_name(n, &width))
        return (tid)(TY_NARROW + width);
    if (name_is(n, "bool"))
        return TY_BOOL;
    if (name_is(n, "float"))
        return TY_FLOAT;
    if (name_is(n, "str"))
        return TY_STR;
    if (name_is(n, "err"))
        return TY_ERR;
    if (name_is(n, "mark"))
        return TY_MARK;
    return TY_NONE;
}

// A type as written in a signature or a declaration: a basic type, or the name of a table of
// records, which is the type of its rows.
static bool source_used(const comp *c, uint32_t m);
static uint32_t find_extern(const comp *c, name n);

static bool module_used(const comp *c, name module);

static tid type_of_name(const comp *c, name n) {
    const tid basic = basic_type(n);
    if (basic != TY_NONE)
        return basic;
    const local *l = c->f ? find_local(c->f, n) : NULL; // a parameter that names a table: a row of it (RFC-0018)
    if (l && is_ref(l->type) && ((const rtype *)c->rtypes.ptr + (l->type - TY_REF))->record != NONE &&
        ((const rtype *)c->rtypes.ptr + (l->type - TY_REF))->kind != GK_INDEX)
        return (tid)(TY_REFROW + l->reg);
    if (name_is(n, "regex") && module_used(c, cname("rex"))) // the type of the module rex, seen where it is used
        return TY_REGEX;
    uint32_t k = name_first(c, (nindex *)&c->ix_dtypes, &c->dtypes, sizeof(dtype), n, c->eval || c->foreign ? 0 : c->base.dtypes,
                            c->dtypes.n, dtype_own, 0);
    if (k != NONE)
        return ((const dtype *)c->dtypes.ptr + k)->alias ? ((const dtype *)c->dtypes.ptr + k)->base
                                                         : (tid)((TY_DISTINCT + k) | (((const dtype *)c->dtypes.ptr + k)->base & TY_SBANK));
    for (uint32_t k = 0; k < c->st->n_handle_types; ++k) { // a type the host gave
        if (name_is(n, c->st->handle_types[k].name))
            return (tid)(TY_HANDLE + k);
    }
    const uint32_t g = find_global(c, n);
    if (g != NONE) {
        const globalsym *sym = (const globalsym *)c->globals.ptr + g;
        if (sym->kind != GK_SCALAR && (sym->forward || sym->record != NONE))
            return row_type(g);
        if (sym->kind == GK_TASKS) // a task of that set
            return row_type(g);
    }
    // a type or a table of records that a module in use exports
    k = name_first(c, (nindex *)&c->ix_dtypes, &c->dtypes, sizeof(dtype), n, 0, c->base.dtypes, dtype_from, NONE);
    if (k != NONE)
        return ((const dtype *)c->dtypes.ptr + k)->alias ? ((const dtype *)c->dtypes.ptr + k)->base
                                                         : (tid)((TY_DISTINCT + k) | (((const dtype *)c->dtypes.ptr + k)->base & TY_SBANK));
    k = name_first(c, (nindex *)&c->ix_globals, &c->globals, sizeof(globalsym), n, 0, c->base.globals, table_from, NONE);
    if (k != NONE)
        return row_type(k);
    return TY_NONE;
}

// The type of blocks with effect `s`: one number per effect (names of parameters do not count).
static bool block_type(comp *c, const sig *s, tid *out) {
    for (uint32_t k = 0; k < s->n_in; ++k) { // RFC-0065 (D0138 3): words only, for now
        if (is_ref(s->in[k]) && (((const rtype *)c->rtypes.ptr + (s->in[k] - TY_REF))->kind == GK_POOL ||
                                 ((const rtype *)c->rtypes.ptr + (s->in[k] - TY_REF))->kind == GK_INDEX))
            return type_error(c, "a pool or an index is taken by a procedure only, not by a block value, a proc type or an inline procedure");
    }
    const sig *all = c->btypes.ptr;
    for (uint32_t k = 0; k < c->btypes.n; ++k) {
        bool same = all[k].n_in == s->n_in && all[k].n_out == s->n_out && all[k].fails == s->fails;
        for (uint32_t j = 0; same && j < s->n_in; ++j)
            same = all[k].in[j] == s->in[j] && all[k].in_owned[j] == s->in_owned[j];
        for (uint32_t j = 0; same && j < s->n_out; ++j)
            same = all[k].out[j] == s->out[j] && all[k].out_owned[j] == s->out_owned[j];
        if (same) {
            *out = (tid)(TY_BLOCK + k);
            return true;
        }
    }
    if (c->btypes.n >= TY_DISTINCT - TY_BLOCK)
        return syntax(c, "too many different block types");
    sig *slot = vec_push(c, &c->btypes, sizeof(sig));
    if (!slot)
        return false;
    *slot = *s;
    slot->names = NULL;
    *out = (tid)(TY_BLOCK + c->btypes.n - 1);
    return true;
}

static uint32_t find_record_any(const comp *c, name n);
static bool     str_capacity(comp *c, uint8_t *out);

// dec ( N ): the current token is the "(" after dec; ends past the ")".
static bool dec_scale(comp *c, tid *out) {
    if (c->tok.kind == PNX_T_INT) { // dec 2 (RFC-0049)
        if (c->tok.integer < 0 || c->tok.integer > 18)
            return type_error(c, "dec N has 0 to 18 digits after the point");
        *out = (tid)(TY_DEC + (uint32_t)c->tok.integer);
        return advance(c);
    }
    return type_error(c, "a decimal type is written dec N, N digits after the point (0 to 18)");
}

static bool ref_word(const comp *c) {
    return is_word(c, PNX_KW_array) || is_word(c, PNX_KW_list) || is_word(c, PNX_KW_queue) || is_word(c, PNX_KW_buffer) ||
           is_word(c, PNX_KW_pool) || is_word(c, PNX_KW_index);
}

static uint32_t     find_record(const comp *c, name n);
static const field *find_field(const comp *c, uint32_t r, name n);

// index T RECORD.FIELD (RFC-0065): an index over T, a pool, array or list of records taken by a parameter written
// before it; the current token is T. `in` and `names` are the parameters read so far.
static bool parse_index_ref(comp *c, rtype *r, const sig *in, const name *names) {
    static const char before[] = "an index parameter names a pool, array or list parameter written before it: ix index p RECORD.FIELD";
    uint32_t at = NONE;
    for (uint32_t k = 0; c->tok.kind == PNX_T_NAME && k < in->n_in; ++k) {
        if (names[k].length && name_eq(names[k], tok_name(c)))
            at = k;
    }
    const rtype *t = at != NONE && is_ref(in->in[at]) ? (const rtype *)c->rtypes.ptr + (in->in[at] - TY_REF) : NULL;
    if (!t || t->record == NONE || (t->kind != GK_POOL && t->kind != GK_ARRAY && t->kind != GK_LIST))
        return type_error(c, before);
    if (!advance(c))
        return false;
    if (c->tok.kind != PNX_T_PATH)
        return syntax(c, "the key of an index is written record.field");
    const name path = tok_name(c);
    uint32_t dot = 0;
    while (path.text[dot] != '.')
        ++dot;
    const field *key = find_record_any(c, (name){path.text, dot}) == t->record
                           ? find_field(c, t->record, (name){path.text + dot + 1, path.length - dot - 1})
                           : NULL;
    if (!key)
        return type_error(c, "the key is a field of the record the table holds");
    if (key->type != TY_INT && key->type != TY_STR && !is_narrow(key->type))
        return type_error(c, "the key of an index is an integer field or a str(N) field");
    r->record = t->record;
    r->strcap = (uint8_t)at;
    r->cell = (tid)((uint32_t)(key - (const field *)c->fields.ptr) - ((const record *)c->records.ptr + t->record)->first);
    return advance(c);
}

// array T, list T, queue T, buffer, pool RECORD or index T RECORD.FIELD: a parameter that takes a collection
// (RFC-0018, RFC-0065); the current token is the kind.
static bool parse_ref(comp *c, tid *out, const sig *in, const name *names) {
    rtype r = {.kind = is_word(c, PNX_KW_array) ? GK_ARRAY : is_word(c, PNX_KW_list) ? GK_LIST
                     : is_word(c, PNX_KW_queue) ? GK_QUEUE : is_word(c, PNX_KW_pool) ? GK_POOL
                     : is_word(c, PNX_KW_index) ? GK_INDEX : GK_BUFFER,
               .record = NONE};
    if (!advance(c))
        return false;
    if (r.kind == GK_INDEX) {
        if (!parse_index_ref(c, &r, in, names))
            return false;
    } else if (r.kind == GK_POOL) { // pool RECORD
        r.record = c->tok.kind == PNX_T_NAME ? find_record_any(c, tok_name(c)) : NONE;
        if (r.record == NONE)
            return type_error(c, "a pool parameter says the record its rows hold: p pool RECORD");
        if (!advance(c))
            return false;
    } else if (r.kind != GK_BUFFER) {
        if (c->tok.kind != PNX_T_NAME)
            return syntax(c, "a collection parameter says what it holds: list int, array city, queue int");
        r.record = find_record_any(c, tok_name(c));
        r.cell = r.record == NONE ? basic_type(tok_name(c)) : TY_NONE;
        const bool dec = r.record == NONE && name_is(tok_name(c), "dec");
        if (r.record == NONE && r.cell == TY_NONE && !dec) { // the rows of a table (RFC-0031)
            const uint32_t table = find_global(c, tok_name(c));
            const globalsym *t = table != NONE ? (const globalsym *)c->globals.ptr + table : NULL;
            if (t && t->kind != GK_SCALAR && t->kind != GK_TASKS && (t->forward || t->record != NONE))
                r.cell = row_type(table);
        }
        if (r.record == NONE && r.cell != TY_INT && r.cell != TY_FLOAT && r.cell != TY_BOOL && r.cell != TY_ERR && r.cell != TY_STR && !dec &&
            !is_row(r.cell) && !is_narrow(r.cell)) // RFC-0062
            return type_error(c, "the cells are int, float, bool, err, dec(N), str(N), a narrow integer type, a record or the rows of a table");
        if (r.kind == GK_QUEUE && (r.record != NONE || r.cell == TY_STR || is_row(r.cell)))
            return type_error(c, "a queue holds int, bool, err, dec(N) or narrow integer values");
        if (!advance(c) || (r.cell == TY_STR && !str_capacity(c, &r.strcap)) || (dec && !dec_scale(c, &r.cell)))
            return false;
    }
    const rtype *all = c->rtypes.ptr;
    for (uint32_t k = 0; k < c->rtypes.n; ++k) {
        if (all[k].kind == r.kind && all[k].cell == r.cell && all[k].strcap == r.strcap && all[k].record == r.record) {
            *out = (tid)(TY_REF + k);
            return true;
        }
    }
    if (c->rtypes.n == 0x300u)
        return syntax(c, "too many different collection parameter types");
    rtype *slot = vec_push(c, &c->rtypes, sizeof(rtype));
    if (!slot)
        return false;
    *slot = r;
    *out = (tid)(TY_REF + c->rtypes.n - 1);
    return true;
}

// "(" effect ")" ; the current token is the "(".
enum { MAX_SIGS = 16 }; // "word (" is six bytes: deeper than this, the signature is past 71 bytes
// `stop` is 0 for the old form in parentheses; for the open form (RFC-0049) it is the word that ends
// the signature (do, or end), which is left for the caller.
static bool parse_sig(comp *c, sig *s, pnx_word_id stop) {
    __builtin_memset(s, 0, sizeof *s);
#define SIG_DONE() (stop ? is_word(c, stop) : c->tok.kind == PNX_T_RPAREN)
    if (!stop) {
        if (c->tok.kind != PNX_T_LPAREN)
            return syntax(c, "a signature is expected here: ( inputs gives results )");
        if (!advance(c))
            return false;
    }
    bool outputs = false, any_named = false, any_bare = false, names_written = false;
    name in_names[MAX_PARAMS] = {0}, out_names[MAX_PARAMS] = {0};
    for (;;) {
        if (SIG_DONE())
            break;
        if (is_word(c, PNX_KW_gives)) {
            if (outputs)
                return syntax(c, "gives is written once in a signature");
            outputs = true;
            if (!advance(c))
                return false;
            continue;
        }
        if (is_word(c, PNX_KW_or)) {
            if (!advance(c))
                return false;
            if (!is_word(c, PNX_KW_fail))
                return syntax(c, "or is followed by fail in a signature");
            if (!advance(c))
                return false;
            if (!SIG_DONE())
                return syntax(c, "or fail ends the signature");
            s->fails = true;
            break;
        }
        // [ name ] [ owned ] type ; a type is a name or word ( effect )
        bool owned = false;
        name param = {0}, type = {0};
        tid  t = TY_NONE;
        if (c->tok.kind == PNX_T_NAME) {
            type = tok_name(c);
            if (!advance(c))
                return false;
            if (c->tok.kind == PNX_T_NAME || is_word(c, PNX_KW_owned) || is_word(c, PNX_KW_word) || is_word(c, PNX_KW_args) ||
                (c->in_host && is_word(c, PNX_KW_buffer)) || (!c->in_host && ref_word(c))) {
                param = type; // it was the name of the parameter
                type = (name){0};
            }
        }
        if (!type.length) {
            if (is_word(c, PNX_KW_owned)) {
                owned = true;
                if (!advance(c))
                    return false;
            }
            if (is_word(c, PNX_KW_word)) // a block: word ( effect ), gone with RFC-0049
                return type_error(c, "the type of a procedure is declared: type Name proc ... end");
            if (c->tok.kind == PNX_T_NAME) {
                type = tok_name(c);
                if (!advance(c))
                    return false;
            } else if (is_word(c, PNX_KW_args)) { // the values of args ... . (RFC-0049)
                if (outputs || owned || c->in_host || c->in_extern)
                    return type_error(c, "an args is only taken by a procedure: it is not given back, owned, or passed to the host");
                t = TY_ARGS;
                if (!advance(c))
                    return false;
            } else if (c->in_host && !outputs && !owned && is_word(c, PNX_KW_buffer)) {
                t = TY_BUF;
                if (!advance(c))
                    return false;
            } else if (!c->in_host && ref_word(c)) { // a collection (RFC-0018)
                if (outputs || owned)
                    return type_error(c, outputs ? "a procedure gives no collection; it takes one as a parameter"
                                                 : "a collection parameter is not owned");
                if (!parse_ref(c, &t, s, in_names))
                    return false;
            } else {
                return name_due(c, "a parameter is a type, or a name and a type");
            }
        }
        if (type.length && name_is(type, "dec") && !c->in_host) {
            if (!dec_scale(c, &t))
                return false;
        } else if (type.length && c->inline_sig && !outputs && !owned && name_is(type, "block")) {
            // act block EFFECT end : the block an inline procedure takes (RFC-0063)
            sig bs;
            c->inline_sig = false;
            if (!parse_sig(c, &bs, PNX_KW_end) || !block_type(c, &bs, &t))
                return false;
            c->inline_sig = true;
            if (!advance(c)) // past end
                return false;
            c->inl_blocks |= 1u << s->n_in;
        } else if (type.length) {
            t = type_of_name(c, type);
        }
        if (t == TY_NONE && c->in_extern && !outputs && !owned && name_is(type, "cstr")) {
            t = TY_STR; // handed to the C function as a NUL-terminated copy
            c->cstr_mask |= 1u << s->n_in;
        }
        if (t == TY_NONE)
            return type_error(c, "this type is not known here");
        uint8_t *count = outputs ? &s->n_out : &s->n_in;
        if (*count == MAX_PARAMS)
            return syntax(c, "too many parameters");
        names_written = names_written || param.length;
        if (outputs) {
            s->out[*count] = t;
            s->out_owned[*count] = owned;
            out_names[*count] = param;
        } else {
            s->in[*count] = t;
            s->in_owned[*count] = owned;
            in_names[*count] = param;
            if (param.length)
                any_named = true;
            else
                any_bare = true;
        }
        ++*count;
        if (c->tok.kind == PNX_T_COMMA) {
            if (!advance(c))
                return false;
            if (c->tok.kind != PNX_T_NAME && !is_word(c, PNX_KW_owned) && !is_word(c, PNX_KW_word) &&
                !is_word(c, PNX_KW_args) && !(!c->in_host && ref_word(c)))
                return name_due(c, "a parameter is expected after the comma");
        } else if (!SIG_DONE() && !is_word(c, PNX_KW_gives) && !is_word(c, PNX_KW_or)) {
            return syntax(c, "parameters are separated by commas");
        }
    }
    if (any_named && any_bare)
        return type_error(c, "inputs are all named or all bare types, not a mix");
    s->named = any_named;
    if (names_written && !c->drop_names) {
        s->names = arena_alloc(c, sizeof(signames) + sizeof(name) * ((size_t)s->n_in + s->n_out));
        if (!s->names)
            return false;
        s->names->n_in = s->n_in;
        __builtin_memcpy(s->names->all, in_names, sizeof(name) * s->n_in);
        __builtin_memcpy(s->names->all + s->n_in, out_names, sizeof(name) * s->n_out);
    }
    return stop ? true : advance(c); // past the ")"
#undef SIG_DONE
}

// The signature as the host writes it: "(last int gives total int)".
static bool sig_text(const comp *c, const sig *s, char *out, size_t cap) {
    size_t n = 0;
#define PUT(text, len)                                                                             \
    do {                                                                                           \
        if (n + (len) >= cap)                                                                      \
            return false;                                                                          \
        __builtin_memcpy(out + n, (text), (len));                                                  \
        n += (len);                                                                                \
    } while (0)
    PUT("(", 1);
    for (uint32_t side = 0; side < 2; ++side) {
        const uint8_t count = side ? s->n_out : s->n_in;
        if (side && count) {
            if (s->n_in)
                PUT(" ", 1);
            PUT("gives ", 6);
        }
        for (uint32_t k = 0; k < count; ++k) {
            const name pn = side ? sig_out_name(s, k) : sig_in_name(s, k);
            const tid kt = side ? s->out[k] : s->in[k];
            if (is_block(kt)) { // word (effect), written out
                char inner[72];
                if (!sig_text(c, (const sig *)c->btypes.ptr + (kt - TY_BLOCK), inner, sizeof inner))
                    return false;
                if (k)
                    PUT(", ", 2);
                if (pn.length) {
                    PUT(pn.text, pn.length);
                    PUT(" ", 1);
                }
                if (side ? s->out_owned[k] : s->in_owned[k])
                    PUT("owned ", 6);
                PUT("word ", 5);
                PUT(inner, __builtin_strlen(inner));
                continue;
            }
            const name tn = type_name(c, kt);
            if (k)
                PUT(", ", 2);
            if (is_ref(kt)) { // list int, array city, queue bool, list str(8), buffer, pool e, index p e.k
                const rtype *r = (const rtype *)c->rtypes.ptr + (kt - TY_REF);
                if (pn.length) {
                    PUT(pn.text, pn.length);
                    PUT(" ", 1);
                }
                PUT(tn.text, tn.length);
                if (r->kind == GK_INDEX) { // the table's parameter by name, and the key field
                    const name   tp  = sig_in_name(s, r->strcap);
                    const record *rc = (const record *)c->records.ptr + r->record;
                    const name   fn_ = ((const field *)c->fields.ptr + rc->first + r->cell)->name;
                    if (!tp.length)
                        return false;
                    PUT(" ", 1);
                    PUT(tp.text, tp.length);
                    PUT(" ", 1);
                    PUT(rc->name.text, rc->name.length);
                    PUT(".", 1);
                    PUT(fn_.text, fn_.length);
                } else if (r->kind != GK_BUFFER) {
                    const name cn = r->record != NONE ? ((const record *)c->records.ptr + r->record)->name
                                                      : type_name(c, r->cell);
                    PUT(" ", 1);
                    PUT(cn.text, cn.length);
                    if (r->cell == TY_STR) {
                        uint8_t digits[24];
                        const uint32_t nd = pnx_format_int(r->strcap, digits);
                        PUT("(", 1);
                        PUT(digits, nd);
                        PUT(")", 1);
                    }
                }
                continue;
            }
            if (pn.length) {
                PUT(pn.text, pn.length);
                PUT(" ", 1);
            }
            if (side ? s->out_owned[k] : s->in_owned[k])
                PUT("owned ", 6);
            if (!side && c->in_extern && (c->cstr_mask >> k & 1u))
                PUT("c", 1);
            PUT(tn.text, tn.length);
            const tid base = base_of(c, kt);
            if (c->in_extern && base != kt && base != TY_INT && base != TY_BOOL && !is_dec(base)) {
                // an extern lays a distinct type out as its base: `label:str` (D0117)
                const name bn = type_name(c, base);
                PUT(":", 1);
                PUT(bn.text, bn.length);
            }
        }
    }
    if (s->fails) {
        if (s->n_in || s->n_out)
            PUT(" ", 1);
        PUT("or fail", 7);
    }
    PUT(")", 1);
#undef PUT
    out[n] = '\0';
    return true;
}

// The signature of a registered host word, read with the same parser.
static bool host_sig(comp *c, const pnx_host *h, sig *s) {
    pnx_lexer temp, *saved_lx = c->lx;
    const pnx_token saved_tok = c->tok;
    char text[sizeof h->signature]; // without the `:base` an extern writes after a distinct type (D0117)
    size_t n = 0;
    for (const char *p = h->signature; *p && n + 1 < sizeof text;) {
        if (*p == ':') {
            for (++p; (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_';)
                ++p;
            continue;
        }
        text[n++] = *p++;
    }
    text[n] = '\0';
    pnx_lex_init(&temp, (const uint8_t *)text, n);
    c->lx = &temp;
    c->in_extern = h->module[0] == '@';
    c->in_host = !c->in_extern;
    c->drop_names = true; // a call needs the types only
    const bool ok = advance(c) && parse_sig(c, s, 0);
    c->in_extern = c->in_host = c->drop_names = false;
    c->lx = saved_lx;
    c->tok = saved_tok;
    if (!ok) { // registration accepted it, so this is a type the compiler does not have yet
        c->err = PINAX_OK;
        return type_error(c, "this host procedure uses a type the compiler does not support yet");
    }
    return true;
}

// The compiler is one translation unit in parts, by role (RFC-0063 section 10), in this order.
#include "pinax_compile_code.h"
#include "pinax_compile_words.h"
#include "pinax_compile_rails.h"
#include "pinax_compile_text.h"
#include "pinax_compile_body.h"
#include "pinax_compile_inline.h"
#include "pinax_compile_defs.h"
#include "pinax_compile_container.h"

#endif // !PINAX_NO_COMPILER

#include "pinax_compile_load.h"
