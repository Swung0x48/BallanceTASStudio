// The generator behind studio_rand.h, in every flavour. Its state is a 32-bit word: by default one per thread seeded
// 1 (as the UCRT's is), or, once a host binds one, the host's own member, so that the state is per engine and a
// snapshot can take it and put it back (studio_snapshot.*).

#include <cstdint>

#include "studio_rand_state.h"

namespace {
thread_local uint32_t t_default_state = 1;
thread_local uint32_t *t_state = nullptr;

uint32_t &state() { return t_state ? *t_state : t_default_state; }
}  // namespace

extern "C" int bts_rand(void) {
    uint32_t &s = state();
    s = s * 214013u + 2531011u;
    return static_cast<int>((s >> 16) & 0x7fffu);
}

extern "C" void bts_srand(unsigned int seed) { state() = seed; }

uint32_t *bts_rand_bind(uint32_t *host_state) {
    uint32_t *previous = t_state;
    t_state = host_state;
    return previous;
}
