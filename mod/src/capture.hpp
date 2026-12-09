#pragma once
// The view block, the mod's side (docs/retail-design.md 2 "Picture" and 5.2 F5; the block is bts_view_header of
// proto/bts_proto.h, the render engine's): the target frame the core asks for, the frame the game has played, and the
// pictures read back from the game's back buffer. And the FPU words around a drawn frame (fpu.cpp).

#include "bts_proto.h"
#include "picture.hpp"

#include "CKAll.h"

#include <cstdint>
#include <string>

namespace btsio {

// The x87 control word and MXCSR (fpu.cpp).
struct FpuWords {
    uint16_t x87 = 0;
    uint32_t mxcsr = 0;
};
FpuWords fpu_read();
// Puts the words back; true when they had changed (a restore was needed).
bool fpu_restore(const FpuWords &w);

class View {
public:
    ~View();
    // Maps the block BTS_RETAIL_VIEW_SHM names and checks it (magic, version, every slot inside the mapping), then
    // marks it attached with no frame played.
    bool open(const std::string &name, std::string &error);
    bool mapped() const { return h_ != nullptr; }
    int64_t target() const;
    // The last frame played: stored after its picture is published, so the core never sees the frame without it.
    void set_frame(int64_t frame);
    // The read-back buffer for the render context's size, once, before the level loads (no allocation while it plays).
    bool prepare(CKRenderContext *rc, std::string &error);
    // From the post-sprite callback of a drawn frame: the back buffer, converted and scaled into the next slot.
    bool capture(CKRenderContext *rc, int64_t frame, double started_ms, std::string &error);
    // The core reads it as the picture's failure (the block's failed flag and error text).
    void fail(const std::string &error);

private:
    bts_view_header *h_ = nullptr;
    void *mapping_ = nullptr;   // HANDLE
    uint8_t *buffer_ = nullptr;   // VirtualAlloc: a large block outside the game's heap
    size_t buffer_size_ = 0;
    bool described_ = false;      // desc_ holds the back buffer's format (asked once)
    VxImageDescEx desc_;
    int planned_w_ = 0, planned_h_ = 0;
    Letterbox box_;
};

}  // namespace btsio
