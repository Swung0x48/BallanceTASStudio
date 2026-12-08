// The record's IVP fields from the 2002 DLL's memory (record.hpp): ivp_time, the PSI counts, the ball's core pose and
// velocities, its friction contacts. S5 ports them from engine/host/studio_host.cpp Host::fill and Host::read_ivp;
// until then retail records carry none of them and BTS_TF_IVP stays off.
#include "record.hpp"

namespace btsio {

bool fill_ivp(CKContext *, bts_trace_record &) { return false; }

}  // namespace btsio
