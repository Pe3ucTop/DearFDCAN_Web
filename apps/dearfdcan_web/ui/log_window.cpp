#include "app_ui.h"
#include "ui/ui_common.h"
#include "webusb_bridge.h"
#include "clipboard.h"
#include "imgui.h"
#include <emscripten.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

// Next to a Copy button: "Copied", or what to do when the browser refused to write the clipboard
void AppUI::ShowClipboardStatus() {
    const std::string text = BrowserClipboard::StatusText();
    if (text.empty()) return;
    ImGui::SameLine();
    if (BrowserClipboard::GetState() == BrowserClipboard::State::Blocked) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.35f, 1.0f), "%s", text.c_str());
    else ImGui::TextDisabled("%s", text.c_str());
}

void AppUI::RenderLogWindow() {
    ImGui::SetNextWindowSize(ImVec2(760, 280), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(60, 120), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Event log###log", &show_log_window_)) {
        ImGui::End();
        return;
    }
    KeepBelowDevicePanel();
    if (ImGui::Button("Copy all")) {
        std::string all;
        for (const LogLine& l : log_) { all += l.text; all += '\n'; }
        ImGui::SetClipboardText(all.c_str());
    }
    ShowClipboardStatus();
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        log_.clear();
        log_dirty_ = true;
    }
    ImGui::SameLine();
    ImGui::Checkbox("Follow", &log_autoscroll_);
    ImGui::SameLine();
    ImGui::TextDisabled("%zu lines, kept in this browser; lines before the dashes are from the previous session", log_.size());

    ImGui::BeginChild("##logtext", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    for (const LogLine& l : log_) {
        if (l.level == 2)      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.40f, 1.0f));
        else if (l.level == 1) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.35f, 1.0f));
        else if (l.level < 0)  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextUnformatted(l.text.c_str());
        if (l.level != 0) ImGui::PopStyleColor();
    }
    if (log_autoscroll_ && (ImGui::IsWindowAppearing() || ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f)) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::End();
}

// ----------------------------------------------------------------------------
