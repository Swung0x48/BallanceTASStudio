/* btstudio.h must compile as plain C (the GUI and CLI may be C++, other bindings may not). */
#include <btstudio/btstudio.h>

uint32_t bts_test_c_header(void) {
    bts_session_options o = {sizeof o};
    bts_notice n;
    (void)n;
    return o.struct_size + bts_api_version();
}
