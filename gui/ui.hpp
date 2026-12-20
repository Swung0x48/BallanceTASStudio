// Look and feel shared by every window: the mockups' colours, the fonts, UI text in two languages, number formats
// and a few drawing helpers (docs/gui.md).
#pragma once

#include <imgui.h>

#include <cstdint>
#include <string>

struct App;

namespace ui {

// Colours of the approved mockups (docs/mockups/*.dc.html).
namespace col {
constexpr ImU32 rgb(uint32_t c, uint32_t a = 255) {
    return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, a);
}
inline ImVec4 vec(uint32_t c, float a = 1.0f) {
    return ImVec4(float((c >> 16) & 0xFF) / 255.0f, float((c >> 8) & 0xFF) / 255.0f, float(c & 0xFF) / 255.0f, a);
}
constexpr uint32_t app_bg = 0x101216, menu_bg = 0x0b0c0f, panel = 0x171a20, title = 0x1e222a, border = 0x262a32,
                   field = 0x22262e, field_border = 0x343a45, field_hover = 0x2c313a, well = 0x0f1115,
                   text = 0xd6d9df, bright = 0xf0f2f5, dim = 0xa3abb8, faint = 0x6f7887, soft = 0xc3c9d3,
                   accent = 0xe0a030, on_accent = 0x101216,
                   ok = 0x8fe0a8, ok_bg = 0x1f3b2a, info = 0x7cc0ff, warn = 0xffb070, warn_bg = 0x3b2a1a,
                   error = 0xff6b6b, error_bg = 0x3b1f22, blue = 0x4aa8ff, picture = 0x0c1a2a,
                   // key tracks and map symbols
                   key_up = 0xe0a030, key_down = 0xd27a5a, key_side = 0x4aa8ff, key_shift = 0x9a7cff,
                   key_space = 0x5ec962, score_ball = 0xe8c34a, extra_life = 0xe05050, checkpoint = 0xff9a3c,
                   trafo = 0xb083ff,
                   // the game's score box under its full glow, behind its white digits (measured on its pictures)
                   score_glow = 0x9a6b06;
}  // namespace col

// UI language (design 13). English is the source language; tr() picks the Chinese text when it is chosen.
// Chinese UI text uses the game's terms (docs/design.md 2): 分数球, 盘点, 生命球, 变球器, 小节, ...
bool chinese();
inline const char* tr(const char* en, const char* zh) { return chinese() ? zh : en; }

// The second that speeds, spins and accelerations are shown per: the user setting "time_unit", "game" or "physics"
// (the default). Every value is kept per physics second, as IVP and the trace have it, and converted where it is
// shown. The level runs the physics at a time factor of 2 (a physics second is half a game second), so per game
// second, as the game's own speedometer (TT SpeedOMeter) measures, a speed or a spin is twice as large and an
// acceleration four times.
bool game_seconds();
void set_game_seconds(bool on);
inline double per_s(double v) { return game_seconds() ? 2 * v : v; }   // a speed or a spin
inline double per_s2(double v) { return game_seconds() ? 4 * v : v; }  // an acceleration
const char* second_name();  // "game second" / "physics second", for the texts that name the unit
// How a channel's or a trace field's value scales with the time unit, by its name ("speed", "velocity.x",
// "acc.total.y", "gravity"): 1 a speed or a spin, 2 an acceleration, 0 anything else (spin_heading included).
int rate_power(const std::string& name);
double in_time_unit(const std::string& name, double v);  // v converted by its rate_power

// Names of the game's things, one wording each (Chinese per docs/design.md 2).
const char* ball_name(int type);        // bts_ball_type: "wood ball" / 木球
const char* contact_name(int kind);     // bts_contact_kind: "floor", "rail", "stopper" / 地面, 钢轨, Stopper ...
const char* airborne();                 // no contact: "airborne" / 空中
std::string event_text(int32_t kind, int32_t a, int32_t b, const char* text);  // a bts_event_kind with its a, b, text
uint32_t event_colour(int32_t kind);

// Fonts. ui() is the default; mono() is for numbers, frame indices and the log. Size 0 = the current size; any other
// size is unscaled, like style.FontSizeBase (push_mono(ImGui::GetStyle().FontSizeBase * 1.2f), never GetFontSize(),
// which has the display scale in it already).
ImFont* font_ui();
ImFont* font_mono();
inline void push_mono(float size = 0.0f) { ImGui::PushFont(font_mono(), size); }
inline void pop_font() { ImGui::PopFont(); }

// Numbers as the mockups write them: thin spaces between thousands ("20 587"), times in seconds ("34.913 s").
std::string frames(int64_t n);
std::string seconds(double ms, int decimals = 3);
// An SR time as the CLI and BML+ 0.3.12 show it: m:ss.mmm, truncated to whole milliseconds ("1:14.446"); "-" if < 0.
std::string sr(double ms);
std::string rate_label(double fps);  // "264 fps · 2x · 2 frames/PSI"
std::string speed_label(double speed);  // "2x game time", "unlimited"
std::string colour_hex(uint32_t rgb);  // "#e0a030"

// The TAS frame rates the menus offer.
constexpr int kRates[] = {66, 132, 264, 396, 528};

// Called by the shell only. setup: the UI and mono fonts and the look at a display scale; set_scale: the look again
// at another scale (sizes and font scale), between frames. setup also merges a CJK system font when one exists, in
// every UI language, so a typed path or a record name with Chinese characters is readable in the English UI too.
// set_chinese switches the language between frames (before ImGui::NewFrame) and returns false when no CJK font was
// found (Chinese glyphs then show as '?', and the UI stays usable). cjk(): a CJK font is loaded.
void setup(float scale);
void set_scale(float scale);
bool set_chinese(bool on);
bool cjk();

// CloseCurrentPopup for a modal that may have opened at the start: ImGui gives the focus back to the window that had
// it, there the last window to appear, which brings a tab of no one's choosing (the Log) to the front of its dock
// node. The focus stays nowhere instead when that window is a tab behind another, or when none had it.
void close_modal();

// A row of controls that wraps: the next item goes on this line when `width` fits before the window's right edge,
// else it starts the next line. Decided from widths alone (a template text's, never a changing value's), so a row
// does not jump as values change.
void same_line_if_fits(float width, float spacing = -1.0f);
float button_width(const char* label);   // a button's width with its frame padding
float label_width(const char* label);    // a text label's width plus the item spacing after it

// A small coloured label ("EXACT", "POSED", ...).
void badge(const char* text, uint32_t fg, uint32_t bg);
// Dim help text that wraps.
void note(const char* text);
// A hover tooltip for the last item.
void tip(const char* text);

// Vector icons, drawn with the draw list so they never depend on a font's glyphs.
enum class Icon { to_start, prev, play, pause, next, to_end, up, down, left, right, tick, cross };
void draw_icon(ImDrawList* dl, Icon icon, ImVec2 centre, float size, ImU32 colour);
// A square button with an icon. accent = the amber primary style.
bool icon_button(const char* id, Icon icon, bool accent = false, float width = 0.0f);
// A green tick or a red cross as wide as a text line, on the text line (checks: the setup wizard, Settings).
void mark(bool ok);

// A button that shows an on / off state. chip: amber when on, a plain button when off (Settings' rates, key paint).
// segment: amber when on, no frame when off (the toolbar's Edit / Compare / Retail). quiet: a light fill when on and
// dim text when off (the Timeline's drag mode, as the Main mockup draws it).
enum class Toggle { chip, segment, quiet };
bool toggle_button(const char* label, bool on, Toggle look = Toggle::chip);
// The aim button (a ring with a cross) that starts a pick in the Game View's picture: amber while picking, greyed when
// it cannot pick (the caller's tooltip says why). True when clicked; hovered: over it (also while greyed).
bool aim_button(const char* id, bool picking, bool can, bool* hovered = nullptr);

// The playback buttons (to start, previous frame, play / pause, next frame, to end) of the toolbar and the Game View.
void transport(App& app, const char* id);

}  // namespace ui
