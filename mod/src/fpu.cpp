// The x87 control word and MXCSR around a drawn frame (docs/retail-design.md 2, "Render and x87"; 5.2 F1 and F5).
// The references never drew during the level, and Direct3D 8 may change the x87 precision while it draws; the words
// are read before a drawn frame's render and put back at the next frame's time hook, so the physics of a drawn run
// runs with the words of a run that draws nothing. Only the control word is loaded: the x87 status and the stack are
// left as they are.

#include "capture.hpp"

#include <xmmintrin.h>

namespace btsio {

FpuWords fpu_read() {
    FpuWords w;
    uint16_t cw = 0;
    __asm fnstcw cw
    w.x87 = cw;
    w.mxcsr = _mm_getcsr();
    return w;
}

bool fpu_restore(const FpuWords &w) {
    const FpuWords now = fpu_read();
    bool changed = false;
    if (now.x87 != w.x87) {
        uint16_t cw = w.x87;
        __asm fldcw cw
        changed = true;
    }
    // MXCSR's control bits only (DAZ, the masks, rounding, FZ): its low six bits are sticky exception flags that any
    // code sets as it computes, and they steer nothing.
    constexpr uint32_t kFlags = 0x3F;
    if ((now.mxcsr & ~kFlags) != (w.mxcsr & ~kFlags)) {
        _mm_setcsr((now.mxcsr & kFlags) | (w.mxcsr & ~kFlags));
        changed = true;
    }
    return changed;
}

}  // namespace btsio
