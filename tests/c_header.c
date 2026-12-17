/* btstudio.h must compile as plain C (the GUI and CLI may be C++, other bindings may not). So must bts_retail.h,
 * which the retail mod and the core share, and bts_snapshot.h, bts_view_ghosts.h, bts_view_probe.h and bts_view_script.h,
 * which the engines and the core share. */
#include <btstudio/btstudio.h>
#include <bts_retail.h>
#include <bts_snapshot.h>
#include <bts_view_ghosts.h>
#include <bts_view_probe.h>
#include <bts_view_script.h>

/* The header's static_assert runs only in C++; this checks the C layout (a negative array size fails to compile). */
typedef char bts_retail_result_is_128_bytes[sizeof(bts_retail_result) == 128 ? 1 : -1];
/* bts_snapshot.h checks its own sizes in C as well; these repeat them where the C build is tested. */
typedef char bts_snapshot_config_is_1072_bytes[sizeof(bts_msg_snapshot_config) == 1072 ? 1 : -1];
typedef char bts_saved_is_88_bytes[sizeof(bts_msg_saved) == 88 ? 1 : -1];
typedef char bts_restore_is_80_bytes[sizeof(bts_msg_restore) == 80 ? 1 : -1];
typedef char bts_restored_is_288_bytes[sizeof(bts_msg_restored) == 288 ? 1 : -1];
typedef char bts_view_ghost_is_56_bytes[sizeof(bts_view_ghost) == 56 ? 1 : -1];
typedef char bts_view_ghost_block_is_528_bytes[sizeof(bts_view_ghost_block) == 528 ? 1 : -1];
typedef char bts_view_body_contact_is_80_bytes[sizeof(bts_view_body_contact) == 80 ? 1 : -1];
typedef char bts_view_joint_is_112_bytes[sizeof(bts_view_joint) == 112 ? 1 : -1];
typedef char bts_view_body_is_1456_bytes[sizeof(bts_view_body) == 1456 ? 1 : -1];
typedef char bts_view_script_behavior_is_16_bytes[sizeof(bts_view_script_behavior) == 16 ? 1 : -1];
typedef char bts_view_script_link_is_8_bytes[sizeof(bts_view_script_link) == 8 ? 1 : -1];

uint32_t bts_test_c_header(void) {
    bts_session_options o = {sizeof o};
    bts_notice n;
    bts_retail_result r = {BTS_RETAIL_VERSION};
    bts_msg_snapshot_config c = {BTS_SNAPSHOT_VERSION};
    bts_snapshot_info si = {sizeof si};
    (void)n;
    return o.struct_size + bts_api_version() + r.version - BTS_RETAIL_VERSION + c.version - BTS_SNAPSHOT_VERSION +
           si.struct_size - (uint32_t)sizeof si;
}
