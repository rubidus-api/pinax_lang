// pinax_config.h - which parts a build holds (D0127). The parts and their macros:
//   rex json csv sheet toml md compiler native   PINAX_NO_REX ... PINAX_NO_COMPILER, PINAX_NO_NATIVE leave the part out
//   failure_trace                                PINAX_NO_FAILURE_TRACE: the places a failure passed are not kept (RFC-0061)
//   fast_float fast_crc                          PINAX_SMALL_FLOAT, PINAX_SMALL_CRC build it small (the same answers)
// An edition sets them: PINAX_EDITION_MIN has none of the parts, PINAX_EDITION_MID the compiler, failure_trace and the two fast ones,
// and without either the build has all. PINAX_WITH_JSON and the like put a part back into an edition. pinax.c begins
// with this file; nob gives proven_c_lib's files the same choice.
#ifndef PINAX_CONFIG_H
#define PINAX_CONFIG_H

#if defined(PINAX_EDITION_MIN) && defined(PINAX_EDITION_MID)
#error "PINAX_EDITION_MIN and PINAX_EDITION_MID: choose one"
#endif

#if defined(PINAX_EDITION_MIN) || defined(PINAX_EDITION_MID)
#if !defined(PINAX_WITH_REX) && !defined(PINAX_NO_REX)
#define PINAX_NO_REX
#endif
#if !defined(PINAX_WITH_JSON) && !defined(PINAX_NO_JSON)
#define PINAX_NO_JSON
#endif
#if !defined(PINAX_WITH_CSV) && !defined(PINAX_NO_CSV)
#define PINAX_NO_CSV
#endif
#if !defined(PINAX_WITH_SHEET) && !defined(PINAX_NO_SHEET)
#define PINAX_NO_SHEET
#endif
#if !defined(PINAX_WITH_TOML) && !defined(PINAX_NO_TOML)
#define PINAX_NO_TOML
#endif
#if !defined(PINAX_WITH_MD) && !defined(PINAX_NO_MD)
#define PINAX_NO_MD
#endif
#if !defined(PINAX_WITH_NATIVE) && !defined(PINAX_NO_NATIVE)
#define PINAX_NO_NATIVE
#endif
#endif

#if defined(PINAX_EDITION_MIN)
#if !defined(PINAX_WITH_FAILURE_TRACE) && !defined(PINAX_NO_FAILURE_TRACE)
#define PINAX_NO_FAILURE_TRACE
#endif
#if !defined(PINAX_WITH_COMPILER) && !defined(PINAX_NO_COMPILER)
#define PINAX_NO_COMPILER
#endif
#if !defined(PINAX_WITH_FAST_FLOAT) && !defined(PINAX_SMALL_FLOAT)
#define PINAX_SMALL_FLOAT
#endif
#if !defined(PINAX_WITH_FAST_CRC) && !defined(PINAX_SMALL_CRC)
#define PINAX_SMALL_CRC
#endif
#endif

#endif // PINAX_CONFIG_H
