// The host's side of the rand redirect (studio_rand.h): where the generator's state lives.
#pragma once

#include <cstdint>

extern "C" int bts_rand(void);
extern "C" void bts_srand(unsigned int seed);

// From now on, on this thread, bts_rand and bts_srand use *host_state (the engine's own word); null: the thread's
// default state again.
// Returns the previous binding, including null.
uint32_t *bts_rand_bind(uint32_t *host_state);

class bts_rand_scope {
public:
    explicit bts_rand_scope(uint32_t &state) : previous_(bts_rand_bind(&state)) {}
    ~bts_rand_scope() { bts_rand_bind(previous_); }
    bts_rand_scope(const bts_rand_scope &) = delete;
    bts_rand_scope &operator=(const bts_rand_scope &) = delete;
private:
    uint32_t *previous_;
};
