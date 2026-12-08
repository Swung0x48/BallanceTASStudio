#define DOCTEST_CONFIG_IMPLEMENT
#include "common.hpp"

int main(int argc, char** argv) {
    // Settings go to a temporary directory, never to the user's config directory.
    std::string dir = u8(test_dir());
    bts_init_options o{sizeof o, dir.c_str()};
    if (bts_init(&o) != BTS_OK) return 1;
    doctest::Context ctx(argc, argv);
    int rc = ctx.run();
    std::error_code ec;
    fs::remove_all(test_dir(), ec);
    return rc;
}
