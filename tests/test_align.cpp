// The Compare workspace's shared axis (gui/align.*): same frame, and same place by anchors with gaps.
#include "align.hpp"

#include <doctest.h>

namespace {

// n frames of 1 ms each: the same-place axis then counts as many milliseconds as frames
align::Input rec(int64_t n, std::vector<align::Event> events) {
    align::Input in;
    in.frames = n;
    in.events = std::move(events);
    in.delta_ms.assign(size_t(n), 1.0f);
    return in;
}

align::Event ev(align::Kind k, int64_t f, int32_t a = 0, float x = 0) {
    align::Event e;
    e.kind = k, e.frame = f, e.a = a;
    e.p[0] = x, e.has_p = true;
    return e;
}

}  // namespace

TEST_CASE("align: the same time puts every record at its frame of that game time, an ended one at its last") {
    align::Input a = rec(100, {}), b = rec(60, {});
    align::Layout L = align::build({a, b}, align::Options{});
    CHECK(L.length == 100);
    CHECK(L.frame_at(0, 30) == 30);
    CHECK(L.frame_at(1, 30) == 30);
    CHECK(L.frame_at(1, 80) == 59);
    CHECK(L.pos_of(1, 59) == 59);
    REQUIRE(L.gaps(1).size() == 1);
    CHECK(L.gaps(1)[0].from == 60);
    CHECK(L.gaps(1)[0].to == 100);
    CHECK(L.gaps(0).empty());
}

TEST_CASE("align: the same place waits at each anchor for the slowest, without stretching anything") {
    // Reference: sector 2 at 100, sector 3 at 300, finish at 500. The other is 20 frames faster to sector 2 and
    // 30 slower from there to sector 3.
    align::Input ref = rec(520, {ev(align::kSector, 100, 2), ev(align::kSector, 300, 3), ev(align::kFinish, 500)});
    align::Input oth = rec(540, {ev(align::kSector, 80, 2), ev(align::kSector, 310, 3), ev(align::kFinish, 515)});
    align::Options o;
    o.position = true;
    align::Layout L = align::build({ref, oth}, o);
    REQUIRE(L.anchors.size() == 3);
    REQUIRE(L.segments.size() == 4);
    // segment 0: ref 100 frames, other 80: the other waits 20 steps at its frame 80
    CHECK(L.segments[0].length == 100);
    CHECK(L.frame_at(1, 79) == 79);
    CHECK(L.frame_at(1, 80) == 80);
    CHECK(L.frame_at(1, 99) == 80);
    CHECK(L.frame_at(1, 100) == 80);  // both at the anchor
    CHECK(L.frame_at(0, 100) == 100);
    // segment 1: ref 200, other 230: the reference waits 30 at its frame 300
    CHECK(L.segments[1].start == 100);
    CHECK(L.segments[1].length == 230);
    CHECK(L.frame_at(0, 100 + 200) == 300);
    CHECK(L.frame_at(0, 100 + 229) == 300);
    CHECK(L.frame_at(1, 100 + 229) == 309);
    CHECK(L.frame_at(1, 330) == 310);
    CHECK(L.frame_at(0, 330) == 300);
    // one frame per step wherever a record plays
    for (int64_t t = 331; t < 400; ++t) CHECK(L.frame_at(0, t) - L.frame_at(0, t - 1) == 1);
    // the gaps are what each was ahead
    auto g1 = L.gaps(1);
    REQUIRE(g1.size() >= 1);
    CHECK(g1[0].from == 80);
    CHECK(g1[0].to == 100);
    auto g0 = L.gaps(0);
    REQUIRE(g0.size() >= 1);
    CHECK(g0[0].from == 300);
    CHECK(g0[0].to == 330);
    CHECK(L.pos_of(1, 80) == 100);
    CHECK(L.pos_of(0, 300) == 330);
}

TEST_CASE("align: anchors the user removed, or of a kind switched off, or out of order, are not used") {
    align::Input ref = rec(400, {ev(align::kSector, 100, 2), ev(align::kBall, 150, 1, 10.f), ev(align::kSector, 200, 3)});
    align::Input oth = rec(400, {ev(align::kSector, 120, 2), ev(align::kBall, 90, 1, 10.f), ev(align::kSector, 210, 3)});
    align::Options o;
    o.position = true;
    align::Layout L = align::build({ref, oth}, o);
    // the ball change comes before sector 2 in the other record: out of order there
    REQUIRE(L.anchors.size() == 3);
    CHECK(L.anchors[0].key == "sector:2");
    CHECK(L.anchors[1].key == "ball:0");
    CHECK(L.anchors[1].state == align::Anchor::out_of_order);
    CHECK(L.anchors[2].state == align::Anchor::used);
    o.off.insert("sector:2");
    L = align::build({ref, oth}, o);
    CHECK(L.anchors[0].state == align::Anchor::off);
    CHECK(L.anchors[1].state == align::Anchor::used);  // now first: no longer out of order
    o.kinds &= ~(1u << align::kBall);
    L = align::build({ref, oth}, o);
    CHECK(L.anchors[1].state == align::Anchor::off);
    CHECK(L.segments.size() == 2);  // only sector 3 is used
}

TEST_CASE("align: a ball change matches only the same new ball near the reference's place, and manual pairs count") {
    align::Input ref = rec(300, {ev(align::kBall, 100, 2, 0.f)});
    align::Input far = rec(300, {ev(align::kBall, 110, 2, 50.f)});
    align::Input other_ball = rec(300, {ev(align::kBall, 110, 3, 0.f)});
    align::Options o;
    o.position = true;
    CHECK(align::build({ref, far}, o).anchors.empty());
    CHECK(align::build({ref, other_ball}, o).anchors.empty());
    o.manual = {{150, 140}, {200, -1}};  // the second is not marked in every record yet
    align::Layout L = align::build({ref, far}, o);
    REQUIRE(L.anchors.size() == 1);
    CHECK(L.anchors[0].key == "manual:0");
    CHECK(L.frame_at(1, 149) == 140);
    CHECK(L.frame_at(1, 150) == 140);
}

TEST_CASE("align: the same place runs in game time, whatever each record's frame rate") {
    // The reference at 264 fps reaches sector 2 after 1000 frames (3787.9 ms); the other at 240 fps after 900 frames
    // (3750 ms): it is 37.9 ms ahead and waits that long, about nine of its frames.
    align::Input ref, oth;
    ref.frames = 2000, oth.frames = 1800;
    ref.delta_ms.assign(2000, 1000.0f / 264), oth.delta_ms.assign(1800, 1000.0f / 240);
    ref.events = {ev(align::kSector, 1000, 2)};
    oth.events = {ev(align::kSector, 900, 2)};
    align::Options o;
    o.position = true;
    align::Layout L = align::build({ref, oth}, o);
    REQUIRE(L.segments.size() == 2);
    CHECK(L.segments[1].start == doctest::Approx(1000 * 1000.0 / 264).epsilon(1e-6));
    auto g = L.gaps(1);
    REQUIRE(!g.empty());
    CHECK(g[0].to - g[0].from == doctest::Approx(1000 * 1000.0 / 264 - 900 * 1000.0 / 240).epsilon(1e-4));
    // each record's frame follows its own game time where it plays
    CHECK(L.frame_at(0, 1000.0) == 264);
    CHECK(L.frame_at(1, 1000.0) == 240);
    CHECK(L.frame_at(1, 3760.0) == 900);  // waiting at its anchor
    CHECK(L.waits(1, 3760.0));
    CHECK(!L.waits(0, 3760.0));
    CHECK(L.pos_of(1, 900) == doctest::Approx(L.segments[1].start));
    CHECK(L.width_of(1, 10) == doctest::Approx(1000.0 / 240));
}

TEST_CASE("align: the same time follows each record's own frame rate") {
    align::Input a, b;
    a.frames = 264, b.frames = 240;
    a.delta_ms.assign(264, 1000.0f / 264), b.delta_ms.assign(240, 1000.0f / 240);
    align::Layout L = align::build({a, b}, align::Options{});
    CHECK(L.length == doctest::Approx(1000.0).epsilon(1e-6));
    CHECK(L.frame_at(0, 500.0) == 132);
    CHECK(L.frame_at(1, 500.0) == 120);
    CHECK(L.gaps(0).empty());
    CHECK(L.gaps(1).empty());
}

TEST_CASE("align: a folded pause takes no time on the axis") {
    // The other record pauses for frames [100, 200): unfolded, the pause runs like any other time.
    align::Input ref = rec(400, {}), oth = rec(500, {});
    oth.paused = {{100, 200}};
    align::Layout plain = align::build({ref, oth}, align::Options{});
    CHECK(plain.frame_at(1, 150.0) == 150);
    CHECK(plain.length == doctest::Approx(500.0));
    // folded, it is at the same time as the reference 100 frames later
    align::Options o;
    o.fold_pauses = true;
    align::Layout L = align::build({ref, oth}, o);
    CHECK(L.frame_at(0, 150.0) == 150);
    CHECK(L.frame_at(1, 150.0) == 250);
    CHECK(L.frame_at(1, 99.0) == 99);
    CHECK(L.frame_at(1, 100.0) == 200);  // the paused frames are cut out
    CHECK(L.width_of(1, 150) == 0.0);
    CHECK(L.pos_of(1, 150) == doctest::Approx(100.0));
    CHECK(L.length == doctest::Approx(400.0));  // 500 frames, 100 of them paused
}
