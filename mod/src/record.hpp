#pragma once
// The trace record's state fields, the image patch and the foreground hand-back: small free functions the player
// calls (docs/retail-design.md 3.1, 5.3).

#include "bts_proto.h"

#include <string>

class CKContext;

namespace btsio {

class Lookup;

// record_basic.cpp: the fields the 11.2 gate reads, at F5 of frame `frame` (Host::fill's state part: frame, delta,
// keys, game time, the ball's flag, type and matrix, sector, points, lives, life bonus). The SR, the event flags and
// the hash are added at F1 of the next frame (Events::finish).
void fill_basic(Lookup &lookup, int64_t frame, const bts_input_frame &in, double game_time, bts_trace_record &r);
// record_ivp.cpp: the IVP fields (S5). False and nothing written until then.
bool fill_ivp(CKContext *context, bts_trace_record &r);

// phys_patch.cpp: the bounded read at RVA 0x28E1 of the loaded physics_RT.dll.
bool apply_bound_read(unsigned char *physics_base, std::string &error);

// focus.cpp: hands the foreground back when this process holds it with a hidden window; the log line, or "".
std::string return_foreground();

}  // namespace btsio
