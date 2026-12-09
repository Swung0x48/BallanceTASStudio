// The view block and the picture read-back (capture.hpp). The read-back is BallrainIO's (Ballrain
// BallrainIO/src/Capture.cpp CaptureFrame, commit 62cc8b1): CKRenderContext::DumpToMemory of the back buffer from a
// post-sprite callback, after the 3D scene, the 2D interface and the sprites are drawn and before the buffer is shown.
// The block's publish order is the render engine's (engine/host/render/studio_view.cpp publish, Studio commit 3542403).
#include "capture.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace btsio {
namespace {
template <class T> std::atomic<T> &at(T &v) {
    static_assert(sizeof(std::atomic<T>) == sizeof(T) && std::atomic<T>::is_always_lock_free, "shared counter");
    return *reinterpret_cast<std::atomic<T> *>(&v);
}
}  // namespace

View::~View() {
    if (buffer_) VirtualFree(buffer_, 0, MEM_RELEASE);
    if (h_) UnmapViewOfFile(h_);
    if (mapping_) CloseHandle(mapping_);
}

bool View::open(const std::string &name, std::string &error) {
    mapping_ = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
    if (!mapping_) {
        error = "cannot open the picture block " + name + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    void *base = MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    MEMORY_BASIC_INFORMATION info{};
    if (!base || !VirtualQuery(base, &info, sizeof(info))) {
        error = "cannot map the picture block " + name + " (error " + std::to_string(GetLastError()) + ")";
        if (base) UnmapViewOfFile(base);
        return false;
    }
    auto *h = static_cast<bts_view_header *>(base);
    const uint64_t size = info.RegionSize;
    bool ok = size >= sizeof(bts_view_header) && h->magic == BTS_VIEW_MAGIC && h->version == BTS_VIEW_VERSION &&
              h->total_size <= size && h->width >= 1 && h->height >= 1 && h->width <= Letterbox::kMaxSide &&
              h->height <= Letterbox::kMaxSide;
    for (int i = 0; ok && i < BTS_VIEW_SLOTS; ++i) {
        const uint64_t bytes = uint64_t(h->width) * h->height * 4, off = h->slots[i].offset;
        ok = off >= sizeof(bts_view_header) && off <= h->total_size && bytes <= h->total_size - off;
    }
    if (!ok) {
        error = "the picture block " + name + " is not a version " + std::to_string(BTS_VIEW_VERSION) +
                " view block that fits its mapping";
        UnmapViewOfFile(base);
        return false;
    }
    h_ = h;
    at(h_->engine_frame).store(-1, std::memory_order_release);
    at(h_->attached).store(1, std::memory_order_release);
    return true;
}

int64_t View::target() const { return h_ ? at(h_->target).load(std::memory_order_acquire) : -1; }

void View::set_frame(int64_t frame) {
    if (h_) at(h_->engine_frame).store(frame, std::memory_order_release);
}

bool View::prepare(CKRenderContext *rc, std::string &error) {
    if (!h_ || buffer_) return true;
    if (!rc || rc->GetWidth() < 1 || rc->GetHeight() < 1) {
        error = "the game has no render context to read pictures from";
        return false;
    }
    // At most 4 bytes a pixel; the read-back's own size is checked against it at each picture.
    buffer_size_ = size_t(rc->GetWidth()) * size_t(rc->GetHeight()) * 4;
    buffer_ = static_cast<uint8_t *>(VirtualAlloc(nullptr, buffer_size_, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!buffer_) {
        error = "no memory for the picture read-back (" + std::to_string(buffer_size_) + " bytes)";
        return false;
    }
    return true;
}

bool View::capture(CKRenderContext *rc, int64_t frame, double started_ms, std::string &error) {
    if (!buffer_) {
        error = "the picture read-back was not prepared";
        return false;
    }
    if (!described_) {   // the format, once: the call with no image only reports the size
        desc_ = VxImageDescEx();
        const int size = rc->DumpToMemory(nullptr, VXBUFFER_BACKBUFFER, desc_);
        if (size <= 0 || size_t(size) > buffer_size_ || desc_.Width < 1 || desc_.Height < 1 ||
            desc_.BytesPerLine < 1 || (desc_.BitsPerPixel != 16 && desc_.BitsPerPixel != 24 && desc_.BitsPerPixel != 32)) {
            error = "the game's back buffer cannot be read (size " + std::to_string(size) + ", " +
                    std::to_string(desc_.BitsPerPixel) + " bits a pixel)";
            return false;
        }
        described_ = true;
    }
    VxImageDescEx d = desc_;
    d.Image = buffer_;
    if (rc->DumpToMemory(nullptr, VXBUFFER_BACKBUFFER, d) <= 0 || d.Width != desc_.Width || d.Height != desc_.Height ||
        d.BytesPerLine != desc_.BytesPerLine || d.BitsPerPixel != desc_.BitsPerPixel) {
        error = "the read-back of frame " + std::to_string(frame) + " failed";
        return false;
    }
    if (d.Width != planned_w_ || d.Height != planned_h_) {
        if (!box_.plan(d.Width, d.Height, int(h_->width), int(h_->height))) {
            error = "the picture size " + std::to_string(d.Width) + " x " + std::to_string(d.Height) + " is not supported";
            return false;
        }
        planned_w_ = d.Width, planned_h_ = d.Height;
    }
    PixelFormat f;
    f.bytes = d.BitsPerPixel / 8;
    f.red = d.RedMask, f.green = d.GreenMask, f.blue = d.BlueMask;

    const uint64_t n = at(h_->published).load(std::memory_order_acquire);
    bts_view_slot &s = h_->slots[n % BTS_VIEW_SLOTS];
    at(s.seq).fetch_add(1);   // odd: being written
    s.frame = frame;
    s.width = h_->width;
    s.height = h_->height;
    s.kind = BTS_VIEW_PIC_EXACT;
    box_.draw(buffer_, d.BytesPerLine, f, reinterpret_cast<uint8_t *>(h_) + s.offset);
    s.render_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count() -
                  started_ms;
    at(s.seq).fetch_add(1);   // even again
    at(h_->published).store(n + 1, std::memory_order_release);
    return true;
}

void View::fail(const std::string &error) {
    if (!h_) return;
    std::snprintf(h_->error, sizeof(h_->error), "%s", error.c_str());
    at(h_->failed).store(1, std::memory_order_release);
}

}  // namespace btsio
