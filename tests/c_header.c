/* btstudio.h must compile as plain C (the GUI and CLI may be C++, other bindings may not). So must bts_retail.h,
 * which the retail mod and the core share, and bts_savestate.h, which the engines and the core share. */
#include <btstudio/btstudio.h>
#include <bts_retail.h>
#include <bts_savestate.h>

/* The header's static_assert runs only in C++; this checks the C layout (a negative array size fails to compile). */
typedef char bts_retail_result_is_128_bytes[sizeof(bts_retail_result) == 128 ? 1 : -1];
/* bts_savestate.h checks its own sizes in C as well; these repeat them where the C build is tested. */
typedef char bts_savestate_config_is_24_bytes[sizeof(bts_msg_savestate_config) == 24 ? 1 : -1];
typedef char bts_saved_is_40_bytes[sizeof(bts_msg_saved) == 40 ? 1 : -1];
typedef char bts_restore_is_24_bytes[sizeof(bts_msg_restore) == 24 ? 1 : -1];
typedef char bts_restored_is_288_bytes[sizeof(bts_msg_restored) == 288 ? 1 : -1];

uint32_t bts_test_c_header(void) {
    bts_session_options o = {sizeof o};
    bts_notice n;
    bts_retail_result r = {BTS_RETAIL_VERSION};
    bts_msg_savestate_config c = {BTS_SAVESTATE_VERSION};
    bts_savestate_info si = {sizeof si};
    (void)n;
    return o.struct_size + bts_api_version() + r.version - BTS_RETAIL_VERSION + c.version - BTS_SAVESTATE_VERSION +
           si.struct_size - (uint32_t)sizeof si;
}
