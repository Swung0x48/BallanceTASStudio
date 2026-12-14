// The Game View's own camera (docs/gui.md "The Game View's picture source", docs/engine.md 11.6): the game's camera,
// the game's 90-degree turns, an orbit about the ball, or a free camera that looks and moves on its own. Only the
// picture changes (bts_view_set_camera: the render host moves the viewpoint of a draw, never the game's camera), so
// nothing of it reaches the game or the record's run.
#include "windows/windows.hpp"

#include "ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

using ui::tr;

namespace {

constexpr float kDeg = 3.14159265358979323846f / 180;

const float* ball_at(const bts_trace_record* r) { return r && (r->flags & BTS_TF_BALL) ? r->ball_matrix + 9 : nullptr; }

// The free camera starts where the game's camera is, looking where it looks.
void place_free(win::ViewCamera& c, const bts_trace_record* r) {
    c.free_yaw = 0, c.free_pitch = 20, c.pos[0] = c.pos[1] = c.pos[2] = 0;
    if (r && (r->flags & BTS_TF_CAMERA)) {
        const float* d = r->camera_dir;
        c.free_yaw = std::atan2(d[0], d[2]) / kDeg;
        c.free_pitch = std::clamp(-std::asin(std::clamp(d[1], -1.0f, 1.0f)) / kDeg, -89.0f, 89.0f);
        for (int i = 0; i < 3; ++i) c.pos[i] = r->camera_pos[i];
    }
    if (const float* b = ball_at(r))
        for (int i = 0; i < 3; ++i) c.offset[i] = c.pos[i] - b[i];
    c.placed = true;
}

// The free camera's axes in the world (left-handed: right = up x forward).
void free_axes(const win::ViewCamera& c, float fwd[3], float right[3], float up[3]) {
    const float h = c.free_yaw * kDeg, p = c.free_pitch * kDeg;
    fwd[0] = std::sin(h) * std::cos(p), fwd[1] = -std::sin(p), fwd[2] = std::cos(h) * std::cos(p);
    right[0] = std::cos(h), right[1] = 0, right[2] = -std::sin(h);
    up[0] = fwd[1] * right[2] - fwd[2] * right[1], up[1] = fwd[2] * right[0] - fwd[0] * right[2],
    up[2] = fwd[0] * right[1] - fwd[1] * right[0];
}

// Moves the free camera by d (world): its offset from the ball while it follows, else its place.
void move_free(win::ViewCamera& c, const float d[3]) {
    float* p = c.follow ? c.offset : c.pos;
    for (int i = 0; i < 3; ++i) p[i] += d[i];
}

}  // namespace

bts_view_camera win::to_view_camera(const ViewCamera& c, const bts_trace_record* r) {
    bts_view_camera v{};
    v.distance = 1;
    switch (c.mode) {
        case ViewCamera::turn90:
            if (c.quarter % 4) v.mode = BTS_CAMERA_ORBIT, v.yaw = float(c.quarter % 4) * 90.0f;
            break;
        case ViewCamera::orbit:
            v.mode = BTS_CAMERA_ORBIT, v.yaw = c.yaw, v.pitch = c.pitch, v.distance = c.distance;
            break;
        case ViewCamera::free: {
            v.mode = BTS_CAMERA_FREE, v.yaw = c.free_yaw, v.pitch = c.free_pitch;
            const float* b = ball_at(r);
            for (int i = 0; i < 3; ++i) v.pos[i] = c.follow && b ? b[i] + c.offset[i] : c.pos[i];
            break;
        }
        default: break;
    }
    return v;
}

namespace {
const char* const kModeEn[] = {"Game camera", "90° turns", "Orbit", "Free camera"};
const char* const kModeZh[] = {"游戏摄像机", "90° 转向", "环绕", "自由摄像机"};

// The combo as wide as its longest choice in this language and font.
float combo_width() {
    float w = 0;
    for (int m = 0; m < 4; ++m) w = std::max(w, ImGui::CalcTextSize(tr(kModeEn[m], kModeZh[m])).x);
    return w + ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.x * 2;
}
}  // namespace

float win::view_camera_controls_width(const ViewCamera& c) {
    const float fs = ImGui::GetFontSize();
    float w = combo_width();
    if (c.mode == ViewCamera::turn90) w += fs * 0.45f + ui::button_width("⟲") + ui::button_width("⟳");
    else if (c.mode == ViewCamera::free) w += fs * 0.3f + ImGui::GetFrameHeight() + ui::label_width(tr("Follow", "跟随"));
    return w;
}

void win::view_camera_controls(ViewCamera& c, const bts_trace_record* r) {
    const float fs = ImGui::GetFontSize();
    const char* const* en = kModeEn;
    const char* const* zh = kModeZh;
    ImGui::SetNextItemWidth(combo_width());
    if (ImGui::BeginCombo("##view_camera", tr(en[c.mode], zh[c.mode]))) {
        for (int m = 0; m < 4; ++m)
            if (ImGui::Selectable(tr(en[m], zh[m]), c.mode == m) && c.mode != m) {
                if (m == ViewCamera::free) {
                    // a free camera starts where the picture's camera is now: the game's when it was off, else the
                    // game's place too (the orbit and the turns are relative to it)
                    place_free(c, r);
                }
                c.mode = ViewCamera::Mode(m);
            }
        ImGui::EndCombo();
    }
    ui::tip(tr("Where the picture is seen from; only the picture changes, never the game or the record's run. Game "
               "camera: the game's own. 90° turns: the game's camera turned about the ball in quarter turns, as the game "
               "turns it (the buttons, or a sideways drag on the picture). Orbit: a drag on the picture turns the camera "
               "about the ball, the wheel moves it nearer or farther. Free camera: a drag looks around, a right or "
               "middle drag (or Shift and a drag) moves it sideways and up, the wheel moves it forward and back; it "
               "follows the ball when Follow is on. A double-click on the picture goes back to the game camera.",
               "画面从哪里看；只改变画面，不影响游戏和记录的运行。游戏摄像机：游戏自己的。90° 转向：像游戏里那样把游戏"
               "摄像机绕球转四分之一圈（用按钮，或在画面上横向拖动）。环绕：在画面上拖动让摄像机绕球旋转，滚轮拉近拉远。"
               "自由摄像机：拖动转动视线，右键或中键拖动（或按住 Shift 拖动）左右上下移动，滚轮前进后退；打开“跟随”时"
               "随球移动。双击画面回到游戏摄像机。"));
    if (c.mode == ViewCamera::turn90) {
        ImGui::SameLine(0, fs * 0.3f);
        if (ImGui::Button("⟲")) --c.quarter;
        ui::tip(tr("A quarter turn to the left.", "向左转四分之一圈。"));
        ImGui::SameLine(0, fs * 0.15f);
        if (ImGui::Button("⟳")) ++c.quarter;
        ui::tip(tr("A quarter turn to the right.", "向右转四分之一圈。"));
        c.quarter = ((c.quarter % 4) + 4) % 4;
    } else if (c.mode == ViewCamera::free) {
        ImGui::SameLine(0, fs * 0.3f);
        bool follow = c.follow;
        if (ImGui::Checkbox(tr("Follow", "跟随"), &follow)) {
            const float* b = ball_at(r);
            if (b) {  // keep the place: the offset from the ball now, or the place it has now
                if (follow) for (int i = 0; i < 3; ++i) c.offset[i] = c.pos[i] - b[i];
                else for (int i = 0; i < 3; ++i) c.pos[i] = b[i] + c.offset[i];
            }
            c.follow = follow;
        }
        ui::tip(tr("On: the camera keeps its place relative to the ball as it moves. Off: it stays where it is in the "
                   "world.",
                   "开启：摄像机和球保持相对位置，随球移动。关闭：摄像机停在世界中的原处。"));
    }
}

void win::view_camera_input(ViewCamera& c, ImVec2 p, ImVec2 size, const bts_trace_record* r) {
    const float fs = ImGui::GetFontSize();
    ImGui::SetCursorScreenPos(p);
    ImGui::InvisibleButton("##view_camera_input", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const ImGuiIO& io = ImGui::GetIO();
    const bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
    const bool moved = io.MouseDelta.x != 0 || io.MouseDelta.y != 0;
    const bool left = ImGui::IsMouseDown(ImGuiMouseButton_Left), other = ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
                                                                       ImGui::IsMouseDown(ImGuiMouseButton_Middle);
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        c.mode = ViewCamera::game;
    } else if (c.mode == ViewCamera::turn90) {
        // a sideways drag of 4 em turns a quarter
        if (active && left) {
            c.drag += io.MouseDelta.x;
            if (std::fabs(c.drag) >= fs * 4) c.quarter += c.drag > 0 ? 1 : -1, c.drag = 0;
            c.quarter = ((c.quarter % 4) + 4) % 4;
        } else {
            c.drag = 0;
        }
    } else if (c.mode == ViewCamera::free) {
        if (!c.placed) place_free(c, r);
        float fwd[3], right[3], up[3];
        free_axes(c, fwd, right, up);
        // the scale of a move: the distance to the ball (at least 4 units) over the picture's width
        float dist = 10;
        if (const float* b = ball_at(r)) {
            const ViewCamera& cc = c;
            const bts_view_camera v = to_view_camera(cc, r);
            dist = std::max(4.0f, std::hypot(v.pos[0] - b[0], v.pos[1] - b[1], v.pos[2] - b[2]));
        }
        if (active && moved && (other || (left && io.KeyShift))) {
            const float k = dist / size.x * 1.2f;
            const float d[3] = {(-io.MouseDelta.x * right[0] + io.MouseDelta.y * up[0]) * k,
                                (-io.MouseDelta.x * right[1] + io.MouseDelta.y * up[1]) * k,
                                (-io.MouseDelta.x * right[2] + io.MouseDelta.y * up[2]) * k};
            move_free(c, d);
        } else if (active && moved && left) {
            c.free_yaw += io.MouseDelta.x * 0.25f;
            c.free_pitch = std::clamp(c.free_pitch + io.MouseDelta.y * 0.25f, -89.0f, 89.0f);
            if (c.free_yaw > 180) c.free_yaw -= 360;
            if (c.free_yaw < -180) c.free_yaw += 360;
        }
        if (hovered && io.MouseWheel != 0) {
            const float step = dist * 0.12f * io.MouseWheel;
            const float d[3] = {fwd[0] * step, fwd[1] * step, fwd[2] * step};
            move_free(c, d);
        }
    } else {  // the game's camera (a drag starts the orbit) or the orbit
        if (active && moved && left) {
            c.mode = ViewCamera::orbit;
            c.yaw += io.MouseDelta.x * 0.4f;
            c.pitch = std::clamp(c.pitch + io.MouseDelta.y * 0.4f, -80.0f, 80.0f);
            if (c.yaw > 180) c.yaw -= 360;
            if (c.yaw < -180) c.yaw += 360;
        }
        if (hovered && io.MouseWheel != 0) {
            c.mode = ViewCamera::orbit;
            c.distance = std::clamp(c.distance * std::pow(0.9f, io.MouseWheel), 0.2f, 8.0f);
        }
    }
    if (hovered && !active)
        ui::tip(c.mode == ViewCamera::free
                    ? tr("Drag to look around, right or middle drag (or Shift and a drag) to move sideways and up, the "
                         "wheel to move forward and back; double-click for the game's camera.",
                         "拖动转动视线，右键或中键拖动（或按住 Shift 拖动）左右上下移动，滚轮前进后退；双击回到游戏摄像机。")
                : c.mode == ViewCamera::turn90
                    ? tr("Drag sideways to turn a quarter, as the game turns its camera; double-click for the game's camera.",
                         "横向拖动转四分之一圈，和游戏里转动摄像机一样；双击回到游戏摄像机。")
                    : tr("Drag to turn the camera about the ball, the wheel to zoom, double-click for the game's camera. "
                         "Only the picture changes: the game, the trace and the results stay as they are.",
                         "拖动让摄像机绕着球旋转，滚轮缩放，双击回到游戏摄像机。只改变画面：游戏、轨迹和成绩都不变。"));
    // the corner: how the camera is set, while it is not the game's
    if (c.mode != ViewCamera::game) {
        char t[128];
        if (c.mode == ViewCamera::turn90) std::snprintf(t, sizeof t, tr("90° turns · %d°", "90° 转向 · %d°"), c.quarter * 90);
        else if (c.mode == ViewCamera::orbit)
            std::snprintf(t, sizeof t, tr("Orbit · %+.0f° %+.0f° · %.2fx", "环绕 · %+.0f° %+.0f° · %.2fx"), c.yaw, c.pitch, c.distance);
        else std::snprintf(t, sizeof t, "%s%s", tr("Free camera", "自由摄像机"), c.follow ? tr(" · following", " · 跟随") : "");
        const ImVec2 ts = ImGui::CalcTextSize(t);
        const ImVec2 at(p.x + size.x - ts.x - fs * 0.6f, p.y + size.y - ts.y - fs * 0.5f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(at.x - fs * 0.3f, at.y - fs * 0.15f), ImVec2(at.x + ts.x + fs * 0.3f, at.y + ts.y + fs * 0.15f),
                          ui::col::rgb(ui::col::app_bg, 190), 3.0f);
        dl->AddText(at, ui::col::rgb(ui::col::soft), t);
    }
}
