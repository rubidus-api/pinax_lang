# docs/tools

What the public tree keeps for the Pinax standard (`../spec/`) and manual (`../manual/`). MIT (see
`../manual/LICENSE-CODE`). The manuscripts and the tools that build the editions from them are not published; the web
editions and the PDFs are built at each release.

| file | does |
|---|---|
| `verify-examples.sh` | `sh docs/tools/verify-examples.sh spec\|manual`: runs every example of a tree with `build/native/pnx` and the library and checks it against its first line |
| `words.py` | writes `src/wasm/words.mjs`, the playground's word list, from the tables of the standard's Markdown edition (`../spec/md-en/`); `--check` fails when it is stale |
| `pinax.sublime-syntax` | code highlighting |
| `move-or-else.py` | `python3 docs/tools/move-or-else.py FILE...`: rewrites the `or_else` forms of before 0.43.0 in place (`or_else drop` to `or_else`, any other `or_else X` to `or_else to e e X`) |
