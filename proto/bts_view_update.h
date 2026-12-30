#pragma once

/* Optional source-engine LOAD flag. The 2002 engine and retail mod keep
 * the base protocol unchanged. Old engines reject an unknown set bit. */
#define BTS_LOAD_VIEW_UPDATE (1u << 6)
