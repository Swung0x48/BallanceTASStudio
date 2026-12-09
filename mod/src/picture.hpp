#pragma once
// The picture's conversion (docs/retail-design.md 2, "Picture"): the game's back buffer, in whatever pixel format the
// device has, into the view block's RGBA8 (alpha 255, row 0 at the top), scaled to the block's size with the
// source's shape kept and black bars where it does not fill the block. Header-only, with no Windows or CK, so the
// Studio's tests include it (tests/test_retail.cpp).
//
// Each target pixel is the average of the source pixels its area covers (a box filter; at least one source pixel,
// so an enlargement repeats pixels). The plan is made once per source size into fixed arrays: drawing allocates
// nothing, as nothing of the mod may while the game plays (design 3.1, "S5 as built").

#include <cstdint>
#include <cstring>

namespace btsio {

struct PixelFormat {
    int bytes = 4;                       // per pixel: 2, 3 or 4
    uint32_t red = 0xFF0000, green = 0xFF00, blue = 0xFF;   // masks of a little-endian pixel value
};

class Letterbox {
public:
    static constexpr int kMaxSide = 4096;

    // false when a size is outside 1..kMaxSide.
    bool plan(int src_w, int src_h, int dst_w, int dst_h) {
        if (src_w < 1 || src_h < 1 || dst_w < 1 || dst_h < 1 || src_w > kMaxSide || src_h > kMaxSide ||
            dst_w > kMaxSide || dst_h > kMaxSide)
            return false;
        sw_ = src_w, sh_ = src_h, dw_ = dst_w, dh_ = dst_h;
        // The largest image of the source's shape that fits, centred.
        if (int64_t(src_w) * dst_h >= int64_t(dst_w) * src_h) {
            iw_ = dst_w;
            ih_ = int((int64_t(dst_w) * src_h * 2 + src_w) / (2 * int64_t(src_w)));
        } else {
            ih_ = dst_h;
            iw_ = int((int64_t(dst_h) * src_w * 2 + src_h) / (2 * int64_t(src_h)));
        }
        if (iw_ < 1) iw_ = 1;
        if (ih_ < 1) ih_ = 1;
        x0_ = (dst_w - iw_) / 2, y0_ = (dst_h - ih_) / 2;
        span(src_w, iw_, col_from_, col_to_);
        span(src_h, ih_, row_from_, row_to_);
        return true;
    }

    int image_width() const { return iw_; }
    int image_height() const { return ih_; }
    int image_x() const { return x0_; }
    int image_y() const { return y0_; }

    // src: src_h rows of `pitch` bytes, top row first; dst: dst_w * dst_h * 4 bytes.
    void draw(const uint8_t *src, int64_t pitch, const PixelFormat &f, uint8_t *dst) const {
        Channel r(f.red), g(f.green), b(f.blue);
        for (int y = 0; y < dh_; ++y) {
            uint8_t *out = dst + int64_t(y) * dw_ * 4;
            const int iy = y - y0_;
            for (int x = 0; x < dw_; ++x, out += 4) {
                const int ix = x - x0_;
                out[3] = 255;
                if (iy < 0 || iy >= ih_ || ix < 0 || ix >= iw_) {
                    out[0] = out[1] = out[2] = 0;
                    continue;
                }
                uint32_t sr = 0, sg = 0, sb = 0, n = 0;
                for (int sy = row_from_[iy]; sy < row_to_[iy]; ++sy) {
                    const uint8_t *p = src + int64_t(sy) * pitch + int64_t(col_from_[ix]) * f.bytes;
                    for (int sx = col_from_[ix]; sx < col_to_[ix]; ++sx, p += f.bytes) {
                        uint32_t v = 0;
                        std::memcpy(&v, p, size_t(f.bytes));
                        sr += r(v), sg += g(v), sb += b(v), ++n;
                    }
                }
                out[0] = uint8_t((sr + n / 2) / n);
                out[1] = uint8_t((sg + n / 2) / n);
                out[2] = uint8_t((sb + n / 2) / n);
            }
        }
    }

private:
    // One channel of a pixel value, widened to 8 bits (a 5-bit 31 is 255).
    struct Channel {
        uint32_t mask, shift = 0, max;
        explicit Channel(uint32_t m) : mask(m) {
            while (mask && !((mask >> shift) & 1u)) ++shift;
            max = mask ? mask >> shift : 1;
        }
        uint32_t operator()(uint32_t v) const { return mask ? ((v & mask) >> shift) * 255u / max : 0; }
    };

    // Target index i of n covers source [from[i], to[i]) of m: never empty.
    static void span(int m, int n, int *from, int *to) {
        for (int i = 0; i < n; ++i) {
            int a = int(int64_t(i) * m / n), b = int(int64_t(i + 1) * m / n);
            if (b <= a) b = a + 1;
            if (b > m) a = m - 1, b = m;
            from[i] = a, to[i] = b;
        }
    }

    int sw_ = 0, sh_ = 0, dw_ = 0, dh_ = 0, iw_ = 0, ih_ = 0, x0_ = 0, y0_ = 0;
    int col_from_[kMaxSide] = {}, col_to_[kMaxSide] = {}, row_from_[kMaxSide] = {}, row_to_[kMaxSide] = {};
};

}  // namespace btsio
