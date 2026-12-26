/* Ballance TAS Studio: the game's rand() and srand(), renamed to a generator whose state the host owns.
 *
 * The UCRT keeps rand()'s state per thread with no way to read or write it, so a snapshot could not carry it. This
 * header is forced into the engine and building-block libraries (common patch 0009, CMake), so their calls, std::rand
 * included, reach bts_rand / bts_srand instead; nothing else in the process is renamed. The generator is the UCRT's
 * (state * 214013 + 2531011, bits 16-30), so the stream after a seed is the stream the game drew before.
 * RAND_MAX is that range, 0x7fff, everywhere: on Linux the C library's 2147483647 made every rand() / RAND_MAX
 * (Random, Random Switch, the particle blocks) near 0.
 * C and C++. */
#ifndef BTS_STUDIO_RAND_H
#define BTS_STUDIO_RAND_H

#include <stdlib.h>
#ifdef __cplusplus
#include <cstdlib>
extern "C" {
#endif

int bts_rand(void);
void bts_srand(unsigned int seed);

#ifdef __cplusplus
}
namespace std {
using ::bts_rand;
using ::bts_srand;
}
#endif

#define rand bts_rand
#define srand bts_srand
#undef RAND_MAX
#define RAND_MAX 0x7fff /* bts_rand's range on every platform, not the C library's (glibc: 2147483647) */

#endif
