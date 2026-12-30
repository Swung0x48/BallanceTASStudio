#include "quirks.hpp"

namespace bts {

namespace {

constexpr uint32_t kSoft = 1u << BTS_BACKEND_X87SOFT;
constexpr uint32_t k2002 = 1u << BTS_BACKEND_PHYS2002;

// docs/engine.md 10 is the long form of every line here.
const QuirkDef kQuirks[] = {
    {{"legacy_edit", "TASSupport legacy edit", "TASSupport 旧版碎片编辑", BTS_QUIRK_SWITCH, 1, 0, 1, 0, kSoft | k2002,
      "",
      "Removes the first Set Position of the three Ball_Explosion scripts before the level loads, so the old ball's "
      "pieces are never physicalized, as TASSupport's legacy mode does.",
      "On is what TASSupport does when a level loads; the 37 reference records pass with it."},
     &Quirks::legacy_edit},
    {{"reset_precision", "Per-level x87 precision reset", "每关重置 x87 精度", BTS_QUIRK_SWITCH, 0, 0, 1, 0,
      kSoft | k2002, "",
      "Resets the x87 model to 24-bit precision at every level load, as BallanceMMO's hosts do.",
      "Off is the 2002 game: 24 bits until the process's first hull, then 64; a TAS replay needs "
      "it off."},
     &Quirks::reset_precision},
    {{"orig_random", "Original Random blocks", "原版 Random 块", BTS_QUIRK_SWITCH, 0, 0, 1, 0, kSoft, "",
      "Keeps the engine's own Random blocks in the trafo explosion scripts instead of BallanceMMO's deterministic "
      "one; the 2002 backend always keeps them.",
      "Off is the default; the 37 reference records pass with it."},
     &Quirks::orig_random},
    {{"view_update", "Turn score balls toward the camera", "让加分小球朝向镜头", BTS_QUIRK_SWITCH, 1, 0, 1, 0, kSoft, "",
      "When drawing a frame, the original game turns the small score balls toward the camera. This moves them "
      "slightly. In rare cases you may collect one a frame earlier or later.",
      "On by default to match the original game. Turn this off for faster simulation. Recordings made with it off "
      "may play differently in the original game. This setting does not affect the 2002 engine or the original game."},
     &Quirks::view_update},
    {{"extra_x87", "Score ball x87 arithmetic", "分数小球 x87 运算", BTS_QUIRK_SWITCH, 1, 0, 1, 0, kSoft | k2002, "",
      "TT Extra (the score ball's six small balls) computes as the 2002 TT_Gravity_RT.dll's x87 code, with an Intel "
      "CPU's rsqrtss for the orbit axes; off runs the Ballanced float code.",
      "The DLL's code read with capstone; ExtraPoint events equal retail on 32/32 judged records on, 13/32 off. "
      "Assumption: the retail machines had Intel CPUs."},
     &Quirks::extra_x87},
    {{"default_mat", "Default Mat at load", "加载时创建 Default Mat", BTS_QUIRK_SWITCH, 1, 0, 1, 0, kSoft | k2002, "",
      "Makes the render manager's Default Mat when the composition loads; off makes it only at the first draw that "
      "needs it (never in an engine that does not draw).",
      "Assumption: retail makes it at its first draw (not measured); on and off are byte-equal at 18 display modes."},
     &Quirks::default_mat},
    {{"screen_modes", "Display modes", "显示模式数", BTS_QUIRK_COUNT, 18, 1, 1024, 0, kSoft | k2002, "",
      "Rows of the ScreenModes list (the NULL rasterizer's 18 modes, repeated from the start past 18). Each row "
      "uses up one CK id, so the count moves every later id and the order scripts run in.",
      "Retail lists the player's own D3D8 driver modes. 18 keeps SR08 on retail, 5 loses it at 7171, 28 with the "
      "Default Mat follows HS09 to its end. Assumption: only the count matters."},
     &Quirks::screen_modes},
    {{"physicalize_bounded_read", "Physicalize bounded read", "Physicalize 限长读取", BTS_QUIRK_SWITCH, 1, 0, 1, 1,
      kSoft,
      "Off writes 8 bytes past an int on Physicalize's stack (undefined behaviour whose effect depends on the "
      "compiler's frame layout).",
      "The source physics' Physicalize reads only the first 4 bytes of the paper ball's legacy 12-byte local 2 "
      "(Concave Count).",
      "The 2002 DLL with the same bound equals retail on all 18 246 lines of SR09; no output moved."},
     nullptr},
    {{"phys2002_bounded_read", "2002 DLL bounded read", "2002 DLL 限长读取", BTS_QUIRK_SWITCH, 1, 0, 1, 1, k2002,
      "Off crashes the 2002 DLL at the first paper ball respawn on level 9.",
      "The 2002 physics_RT.dll's Physicalize (patched at RVA 0x28E1) reads only the first 4 bytes of the paper "
      "ball's legacy local 2.",
      "With it SR09 equals retail on all 18 246 lines, past the paper respawn."},
     nullptr},
    {{"crt_seed", "Fixed rand() seed", "固定 rand() 种子", BTS_QUIRK_SWITCH, 1, 0, 1, 1, kSoft | k2002,
      "Retail seeds rand() with the clock, which no run can repeat.",
      "Seeds the C runtime's rand() with 1 after the engine starts.",
      "The ball does not depend on rand(); decorations do."},
     nullptr},
};

}  // namespace

std::span<const QuirkDef> quirk_table() { return kQuirks; }

const QuirkDef* find_quirk(const std::string& id) {
    for (const QuirkDef& q : kQuirks)
        if (id == q.info.id) return &q;
    return nullptr;
}

const QuirkDef& settable_quirk(const std::string& id, int32_t value) {
    const QuirkDef* q = find_quirk(id);
    if (!q) fail(BTS_E_ARG, "unknown quirk " + id);
    if (!q->field) fail(BTS_E_ARG, "quirk " + id + " is locked on: " + q->info.locked_reason);
    if (value < q->info.min_value || value > q->info.max_value)
        fail(BTS_E_ARG, "quirk " + id + " is " + std::to_string(q->info.min_value) + ".." +
                            std::to_string(q->info.max_value) + ", not " + std::to_string(value));
    return *q;
}

uint32_t quirk_load_flags(const Quirks& q) {
    return (q.legacy_edit ? uint32_t{BTS_LOAD_LEGACY_EDIT} : 0u) |
           (q.reset_precision ? uint32_t{BTS_LOAD_RESET_PRECISION} : 0u) |
           (q.orig_random ? uint32_t{BTS_LOAD_ORIG_RANDOM} : 0u) | (q.extra_x87 ? uint32_t{BTS_LOAD_EXTRA_X87} : 0u) |
           (q.default_mat ? uint32_t{BTS_LOAD_DEFAULT_MAT} : 0u);
}

}  // namespace bts
