// The Compare workspace's shared axis (gui/align.*): same frame, and same place by anchors with gaps.
#include "align.hpp"

#include <doctest.h>

namespace {

align::Event ev(align::Kind k, int64_t f, int32_t a = 0, float x = 0) {
    align::Event e;
    e.kind = k, e.frame = f, e.a = a;
    e.p[0] = x, e.has_p = true;
    return e;
}

}  // namespace

TEST_CASE("align: the same frame puts every record at the axis step's frame, an ended one at its last") {
    align::Input a{100, {}}, b{60, {}};
    align::Layout L = align::build({a, b}, align::Options{});
    CHECK(L.length == 100);
    CHECK(L.frame_at(0, 30) == 30);
    CHECK(L.frame_at(1, 30) == 30);
    CHECK(L.frame_at(1, 80) == 59);
    CHECK(L.step_of(1, 59) == 59);
    REQUIRE(L.gaps(1).size() == 1);
    CHECK(L.gaps(1)[0].from == 60);
    CHECK(L.gaps(1)[0].to == 100);
    CHECK(L.gaps(0).empty());
}

TEST_CASE("align: the same place waits at each anchor for the slowest, without stretching anything") {
    // Reference: sector 2 at 100, sector 3 at 300, finish at 500. The other is 20 frames faster to sector 2 and
    // 30 slower from there to sector 3.
    align::Input ref{520, {ev(align::kSector, 100, 2), ev(align::kSector, 300, 3), ev(align::kFinish, 500)}};
    align::Input oth{540, {ev(align::kSector, 80, 2), ev(align::kSector, 310, 3), ev(align::kFinish, 515)}};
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
    CHECK(L.step_of(1, 80) == 100);
    CHECK(L.step_of(0, 300) == 330);
}

TEST_CASE("align: anchors the user removed, or of a kind switched off, or out of order, are not used") {
    align::Input ref{400, {ev(align::kSector, 100, 2), ev(align::kBall, 150, 1, 10.f), ev(align::kSector, 200, 3)}};
    align::Input oth{400, {ev(align::kSector, 120, 2), ev(align::kBall, 90, 1, 10.f), ev(align::kSector, 210, 3)}};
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
    align::Input ref{300, {ev(align::kBall, 100, 2, 0.f)}};
    align::Input far{300, {ev(align::kBall, 110, 2, 50.f)}};
    align::Input other_ball{300, {ev(align::kBall, 110, 3, 0.f)}};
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
