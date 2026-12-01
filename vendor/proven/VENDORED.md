# Vendored proven_c_lib

A copied snapshot of proven_c_lib (MIT, same author). Do not edit files here; if a proven
defect is found or a feature is missing, report it to proven_c_lib and resync from a fixed
release.

- Snapshot: tag `v0.126.0`, commit `27bb53d` of the public repository, taken 2026-12-01 from the
  release tag (`include/`, `src/`, `platform/`, `math/`, `LICENSE`, `THIRD_PARTY_NOTICES.md`): proven_base and,
  new, proven_math. It replaced `v0.125.0` (`e7ae08b`, 2026-11-30), which replaced `v0.124.0` (`1b6b4db`, 2026-11-30), which replaced `v0.123.1` (`a826d30`, 2026-11-29), which replaced `v0.121.0` (`89f76ba`, 2026-11-27), which replaced `v0.120.0` (`3df704c6`, the same day), which replaced `v0.119.0` (`eb852acf`, 2026-11-19), which replaced `v0.114.1` (`d9219d55`, 2026-11-13), which replaced `v0.114.0` (`5236974e`, 2026-11-13), which replaced `v0.113.0` (`bd93f44d`, 2026-11-11), which replaced `v0.112.3` (`8bd8d205`, 2026-11-09), which replaced `v0.108.0` (`1d9989c4`,
  2026-11-02) and `v0.33.0` (`b0de5ec`, 2026-10-12). `nob.c` lists the files Pinax compiles.
- v0.126.0: temporary files in `fs.h` (`file.open_temp` uses them); `thread.h` with `proven_sys_lock.*` is copied and not
  compiled.
- v0.125.0: proven_math's integer path is faster with the same results, and `math/src/cm/compoundf.c` is new (listed in
  `nob.c` with the other cm files); proven_base gains `unicode.h` (its four files are copied and not compiled) and calendar
  time in `time.c`. Nothing Pinax calls changed its meaning.
- v0.124.0: `PROVEN_FLOAT_DECIMAL_SMALL` (our request): without it the same code as before. Four files change
  (`float_config.h`, `version.h`, `float_decimal.c`, `float_decimal_tables.h`).
- v0.122.0 to v0.123.1: proven_math gains the rest of C23's functions (`float_math.c` names every file of
  `math/src/cm/`, so `nob.c` lists them all, compiles them with a section a function and drops what `math` does not
  use), and `proven_float_atan2` on the integer path rounds a subnormal near tie rightly (our report). proven_base adds
  `bit.h`, `bytes`, `numfmt` and words of `u8str` that Pinax does not call; `float_ops.c` is larger.
- v0.121.0: proven_base changes only `version.h`; in proven_math, `float_math.h` takes the FPU path (CORE-MATH's code)
  on wasm too, with the same bits, and `math/src/cm/cm_rt_wasm.c` (new) gives the 128-bit helpers clang needs on
  wasm32 as weak symbols: add it when the cm files are listed one by one.
- v0.120.0: proven_base changes thirteen files: `hash.c` folds CRC-32 and CRC-64 with the processor's carry-less
  multiply where it has one (`platform/proven_sys_crc.c`, new, hosted only, so `nob.c` adds it to the hosted lists
  and to `pinax.c`; a freestanding build keeps the tables), `utf.c`, `float_decimal.c`, `random.c` and
  `proven_sys_random.c`, and their headers. `math/` is proven_math, a library of its own: `float_ops.h` (sqrt,
  rounding, fmin/fmax, fmod, frexp/ldexp, conversions) and `float_math.h` (exp, log, pow, sin, cos, tan, atan2,
  correctly rounded; `math/src/cm/` is CORE-MATH, MIT, see `THIRD_PARTY_NOTICES.md`). It is copied for Pinax's
  `math` module (RFC-0056 phase 3) and not compiled yet.
- v0.115.0 to v0.119.0 change proven_base in seven files only (`random.h`, `random.c`, `platform/proven_sys_random.*`, `float_decimal.c`, `alias_xcv.h`, `version.h`): the random generators are reworked and the exact float formatting is faster, with the same output; the rest of those releases is the Zstandard and Brotli encoders and the cryptography, which are libraries of their own and not copied. Pinax calls `proven_random_u64` and `proven_xoshiro256ss_seed` (the `random` host module), whose signatures did not change.
- v0.114.1 is a patch (faster exact float formatting, same output; `proven_ws_stream_send` RESET contract documented). v0.114.0 makes `{:g}` printf's `%g` (the shortest round-trip form is `{:r}`); Pinax uses neither.
- Not copied: since v0.113.0 the cryptography (`crypto/`, proven_crypto) and compression
  (`codec/`, proven_codec) parts, and since v0.111.0 the network parts (`net/`, proven_net), are
  libraries of their own. Pinax calls none of them (CRC-32 stays in proven_base's `hash.h`).
- Build flags: `nob.c` compiles these files with proven's own flag set
  (`-std=c23 -Wall -Wextra -Werror`, no `-pedantic`, which rejects its `__int128`).
  Pinax's own sources keep `-pedantic`.
