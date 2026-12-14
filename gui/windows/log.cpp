// Log (design 13): core and engine messages, newest at the bottom.
#include "windows/windows.hpp"

#include "app.hpp"
#include "ui.hpp"

#include <algorithm>
#include <string>

using ui::tr;

namespace {

struct State {
    int min_level = 1;  // info and above
    bool follow = true;
    ImGuiTextFilter filter;
    size_t seen = 0;
} g;

const char* level_name(int level) {
    static const char* const names[] = {"DEBUG", "INFO", "WARN", "ERROR"};
    return names[level < 0 ? 0 : level > 3 ? 3 : level];
}

uint32_t level_colour(int level) {
    switch (level) {
        case 0: return ui::col::faint;
        case 2: return ui::col::warn;
        case 3: return ui::col::error;
        default: return ui::col::info;
    }
}

}  // namespace

void win::log(App& app) {
    const char* levels[] = {tr("Debug", "调试"), tr("Info", "信息"), tr("Warnings", "警告"), tr("Errors", "错误")};
    // One row that wraps in a narrow window; the filter gives way first (down to 6 em).
    const float em = ImGui::GetFontSize();
    ImGui::SetNextItemWidth(em * 8.0f);
    ImGui::Combo("##level", &g.min_level, levels, 4);
    const float rest = ImGui::GetStyle().ItemSpacing.x * 3 + ImGui::GetFrameHeight() + ui::label_width(tr("Follow", "跟随")) +
                       ui::button_width(tr("Copy", "复制")) + ui::button_width(tr("Clear", "清空"));
    ImGui::SameLine();
    const float filter_w = std::clamp(ImGui::GetContentRegionAvail().x - rest, em * 6.0f, em * 13.0f);
    if (ImGui::GetContentRegionAvail().x < filter_w) ImGui::NewLine();
    ImGui::SetNextItemWidth(filter_w);
    g.filter.DrawWithHint("##filter", tr("filter", "过滤"));
    ui::same_line_if_fits(ImGui::GetFrameHeight() + ui::label_width(tr("Follow", "跟随")));
    ImGui::Checkbox(tr("Follow", "跟随"), &g.follow);
    ui::same_line_if_fits(ui::button_width(tr("Copy", "复制")));
    bool copy = ImGui::Button(tr("Copy", "复制"));
    ui::same_line_if_fits(ui::button_width(tr("Clear", "清空")));
    if (ImGui::Button(tr("Clear", "清空"))) app.log.clear(), g.seen = 0;

    // The lines shown, as indices into the log.
    std::vector<int> shown;
    for (int i = 0; i < int(app.log.size()); ++i)
        if (app.log[size_t(i)].level >= g.min_level && g.filter.PassFilter(app.log[size_t(i)].text.c_str())) shown.push_back(i);
    if (copy) {
        std::string text;
        for (int i : shown) {
            const LogLine& l = app.log[size_t(i)];
            text += l.time + " " + level_name(l.level) + " " + l.text + "\n";
        }
        ImGui::SetClipboardText(text.c_str());
    }

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::col::vec(ui::col::well));
    if (ImGui::BeginChild("lines", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
        ui::push_mono(ImGui::GetStyle().FontSizeBase * 0.92f);
        ImGuiListClipper clipper;
        clipper.Begin(int(shown.size()));
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const LogLine& l = app.log[size_t(shown[size_t(row)])];
                ImGui::TextColored(ui::col::vec(ui::col::faint), "%s", l.time.c_str());
                ImGui::SameLine();
                ImGui::TextColored(ui::col::vec(level_colour(l.level)), "%-5s", level_name(l.level));
                ImGui::SameLine();
                ImGui::TextUnformatted(l.text.c_str());
            }
        }
        if (g.follow && app.log.size() != g.seen) ImGui::SetScrollHereY(1.0f);
        g.seen = app.log.size();
        ui::pop_font();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}
