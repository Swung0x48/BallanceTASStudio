// Legacy .tas: round trip, the zlib header, corrupt files, and (when BTS_REFERENCE_DIR is set) the reference records.
#include "common.hpp"

#include <miniz.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace {

std::vector<uint8_t> slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void spill(const fs::path& p, const std::vector<uint8_t>& d) {
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
}

// A .tas whose header says `header` bytes, holding `payload` compressed.
std::vector<uint8_t> craft(uint32_t header, const std::vector<uint8_t>& payload) {
    mz_ulong cap = mz_compressBound(mz_ulong(payload.size()));
    std::vector<uint8_t> out(4 + cap);
    std::memcpy(out.data(), &header, 4);
    REQUIRE(mz_compress2(out.data() + 4, &cap, payload.data(), mz_ulong(payload.size()), 9) == MZ_OK);
    out.resize(4 + cap);
    return out;
}

bts_status import(const fs::path& p) {
    bts_project* pr = nullptr;
    REQUIRE_OK(bts_project_new(&pr));
    bts_status s = bts_record_import_tas(pr, u8(p).c_str(), 1, nullptr);
    bts_project_close(pr);
    return s;
}

}  // namespace

TEST_CASE("tas round trip keeps every frame and writes the 78 DA header") {
    bts_project* p = nullptr;
    REQUIRE_OK(bts_project_new(&p));
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_create(p, "rt", 1, 1000, 264, &r));
    REQUIRE_OK(bts_edit_set_keys(p, r, 10, 50, BTS_KEY_UP | BTS_KEY_SHIFT, BTS_KEY_UP | BTS_KEY_SHIFT));
    REQUIRE_OK(bts_edit_set_rate(p, r, 500, 100, 132, BTS_RATE_KEEP_FRAMES, nullptr));
    // An unknown key bit is kept, though it cannot be edited.
    bts_frame odd{3.0f, 1u << 12 | BTS_KEY_LEFT};
    REQUIRE_OK(bts_edit_set_frames(p, r, 999, 1, &odd));
    CHECK(bts_edit_set_keys(p, r, 0, 1, 1u << 12, 0) == BTS_E_ARG);
    // A delta is finite and >= 0; zero is allowed.
    bts_frame bad[2] = {{NAN, 0}, {-1.0f, 0}}, zero{0.0f, 0};
    CHECK(bts_edit_set_frames(p, r, 0, 1, &bad[0]) == BTS_E_ARG);
    CHECK(bts_edit_insert_frames(p, r, 0, 1, &bad[1]) == BTS_E_ARG);
    REQUIRE_OK(bts_edit_set_frames(p, r, 998, 1, &zero));

    fs::path file = test_dir() / "rt.tas";
    REQUIRE_OK(bts_record_export_tas(p, r, u8(file).c_str()));
    auto bytes = slurp(file);
    REQUIRE(bytes.size() > 6);
    uint32_t header;
    std::memcpy(&header, bytes.data(), 4);
    CHECK(header == 1000 * 8);
    CHECK(bytes[4] == 0x78);
    CHECK(bytes[5] == 0xDA);

    bts_record_id r2 = 0;
    CHECK(bts_record_import_tas(p, u8(file).c_str(), 14, &r2) == BTS_E_ARG);
    REQUIRE_OK(bts_record_import_tas(p, u8(file).c_str(), 1, &r2));
    auto a = frames_of(p, r), b = frames_of(p, r2);
    REQUIRE(a.size() == b.size());
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(bts_frame)) == 0);
    bts_record_info info{};
    REQUIRE_OK(bts_record_info_get(p, r2, &info));
    CHECK(info.unknown_keys == 1u << 12);
    // Two records never share a .tas: a second import of the file gets no path (save gives it one), and no record can
    // be pointed at it, however the path is spelled.
    bts_record_id r3 = 0;
    REQUIRE_OK(bts_record_import_tas(p, u8(test_dir() / "." / "rt.tas").c_str(), 1, &r3));
    REQUIRE_OK(bts_record_info_get(p, r3, &info));
    CHECK(std::string(info.tas_path).empty());
    CHECK(bts_record_set(p, r3, "tas", u8(file).c_str()) == BTS_E_ARG);
    bts_project_close(p);
}

TEST_CASE("corrupt tas files are refused") {
    std::vector<uint8_t> payload(64);
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = uint8_t(i * 7) & (i % 8 == 3 ? 0x7F : 0xFF);  // deltas > 0
    fs::path f = test_dir() / "bad.tas";

    spill(f, craft(64, payload));
    CHECK(import(f) == BTS_OK);

    spill(f, craft(72, payload));  // header longer than the stream
    CHECK(import(f) == BTS_E_FORMAT);

    auto good = craft(64, payload);
    auto trailing = good;
    trailing.push_back(0);
    spill(f, trailing);
    CHECK(import(f) == BTS_E_FORMAT);

    auto truncated = good;
    truncated.resize(truncated.size() - 6);
    spill(f, truncated);
    CHECK(import(f) == BTS_E_FORMAT);

    spill(f, craft(60, std::vector<uint8_t>(payload.begin(), payload.begin() + 60)));  // not a multiple of 8
    CHECK(import(f) == BTS_E_FORMAT);

    spill(f, {64, 0, 0, 0, 1, 2, 3, 4, 5, 6});  // not a zlib stream
    CHECK(import(f) == BTS_E_FORMAT);

    // Deltas that are NaN, infinite or negative, in a .tas and in a raw file.
    for (float delta : {NAN, INFINITY, -1.5f}) {
        auto frames = payload;
        std::memcpy(&frames[8], &delta, 4);  // frame 1
        spill(f, craft(64, frames));
        CHECK(import(f) == BTS_E_FORMAT);
        fs::path raw = test_dir() / "bad.raw";
        spill(raw, frames);
        bts_project* pr = nullptr;
        REQUIRE_OK(bts_project_new(&pr));
        CHECK(bts_record_import_raw(pr, u8(raw).c_str(), 1, nullptr) == BTS_E_FORMAT);
        bts_project_close(pr);
    }
}

TEST_CASE("reference records read with the frame counts of their meta.json") {
    const char* dir = std::getenv("BTS_REFERENCE_DIR");
    if (!dir || !*dir) {
        MESSAGE("BTS_REFERENCE_DIR is not set; skipped");
        return;
    }
    int checked = 0;
    for (const auto& e : fs::directory_iterator(fs::path(dir))) {
        fs::path tas = e.path() / "record.tas", meta = e.path() / "meta.json";
        if (!fs::exists(tas) || !fs::exists(meta)) continue;
        auto m = slurp(meta);
        std::string text(m.begin(), m.end());
        size_t at = text.find("\"record_frames\":");
        REQUIRE(at != std::string::npos);
        long long expected = std::atoll(text.c_str() + at + 16);

        bts_project* p = nullptr;
        REQUIRE_OK(bts_project_new(&p));
        bts_record_id r = 0;
        REQUIRE_OK(bts_record_import_tas(p, u8(tas).c_str(), 1, &r));
        auto frames = frames_of(p, r);
        CHECK_MESSAGE(static_cast<long long>(frames.size()) == expected, u8(e.path()));
        auto orig = slurp(tas);
        CHECK(orig[4] == 0x78);
        CHECK(orig[5] == 0xDA);
        fs::path out = test_dir() / "ref.tas";
        REQUIRE_OK(bts_record_export_tas(p, r, u8(out).c_str()));
        bts_record_id r2 = 0;
        REQUIRE_OK(bts_record_import_tas(p, u8(out).c_str(), 1, &r2));
        auto again = frames_of(p, r2);
        CHECK(std::memcmp(frames.data(), again.data(), frames.size() * sizeof(bts_frame)) == 0);
        bts_project_close(p);
        ++checked;
    }
    MESSAGE(checked << " reference records checked");
    CHECK(checked > 0);
}
