// The host's side of the rand redirect (studio_rand.h): where the generator's state lives.
#pragma once

#include <cstdint>

extern "C" int bts_rand(void);
extern "C" void bts_srand(unsigned int seed);

// From now on, on this thread, bts_rand and bts_srand use *host_state (the engine's own word); null: the thread's
// default state again.
void bts_rand_bind(uint32_t *host_state);
