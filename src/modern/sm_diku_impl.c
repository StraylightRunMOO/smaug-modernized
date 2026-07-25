/*
 * sm_diku_impl.c - single translation unit carrying libdiku's parser
 * implementation (DIKU_PARSER_IMPLEMENTATION).
 *
 * MEMENTO_IMPLEMENTATION lives in sm_alloc.c: exactly one memento
 * implementation per link, shared by libdiku and the modern core.
 *
 * The vendored headers are upstream code; shield their warnings so this
 * TU stays clean under -Wall -Wextra -pedantic -Werror.
 */
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wpedantic"
#endif

#define DIKU_PARSER_IMPLEMENTATION
#include <diku.h>

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/* GCC attributes "defined but never used"-style diagnostics for statics
 * in the vendored implementation to the diagnostic state at end of TU. */
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
