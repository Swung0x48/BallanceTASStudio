/*
 * btstudio_internal.h - entry points for the core's own tests; not part of the API a front end uses.
 */
#ifndef BTSTUDIO_INTERNAL_H
#define BTSTUDIO_INTERNAL_H

#include "btstudio.h"

#ifdef __cplusplus
extern "C" {
#endif

/* bts_engine_resolve with base_dir in place of the core library's directory (the bundled engines are looked for under
 * base_dir/engine/<flavour>/). base_dir NULL or "" = no bundled engine. */
BTS_API bts_status bts_engine_resolve_at(const char* base_dir, int32_t kind, const char* engine_path,
                                         bts_engine_info* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BTSTUDIO_INTERNAL_H */
