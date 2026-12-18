// GPIO pins of developer boards and the BOOT0 pin (CANable 2.5 firmware 0x261213, gs_usb with the Elmue protocol): a section of the
// device settings window. The firmware sets a pin as output (low / high) or input (no pull / pull-down / pull-up) and reads its level;
// it refuses the pins of CAN, LEDs, termination, USB, SWD, quartz and reset. It cannot tell a pin's mode, so the mode shown is the
// one this page set.
#include "app_ui.h"
#include "ui/ui_common.h"
#include "imgui.h"
#include <algorithm>

namespace {

const ElmPinOp kGpioOps[] = {ELM_PIN_OUT_LOW, ELM_PIN_OUT_HIGH, ELM_PIN_IN_NO_PULL, ELM_PIN_IN_PULL_DOWN, ELM_PIN_IN_PULL_UP};
constexpr double kAutoReadMs = 500.0;

void LevelText(const AdapterPin& p) {
    if (p.state < 0) ImGui::TextDisabled("?");
    else if (p.state & ELM_PIN_STATE_HIGH) ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "HIGH");
    else ImGui::TextColored(ImVec4(0.6f, 0.7f, 1.0f, 1.0f), "LOW");
}

}  // namespace

void AppUI::RenderPinsSection(int dev) {
    const int root = ChannelRoot(dev);
    DeviceSlot& d = devices_[root];
    if (d.protocol != PROTOCOL_GS_USB_CANDLELIGHT || d.is_serial) return;    // other adapters have no pin requests
    if (!ImGui::CollapsingHeader("GPIO pins###gpio")) return;

    const std::string why = PinsUnavailable(dev);
    if (!why.empty()) {
        ImGui::TextDisabled("Not available: %s", why.c_str());
        return;
    }
    ImGui::TextWrapped("Pins of developer boards. The adapter refuses the pins of CAN, LEDs, termination, USB, SWD, quartz and reset; "
                       "a pin that does not exist on the processor is not refused. Outputs are not short-circuit proof.");

    // add a pin: port and number
    static const char* const kPorts[] = {"A", "B", "C", "D", "E", "F", "G"};
    ImGui::SetNextItemWidth(50);
    ImGui::Combo("Port", &new_pin_port_, kPorts, IM_ARRAYSIZE(kPorts));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    ImGui::InputInt("Pin", &new_pin_no_, 1, 4);
    new_pin_no_ = std::clamp(new_pin_no_, 0, 15);
    ImGui::SameLine();
    const uint16_t new_id = ElmPinId(static_cast<char>('A' + new_pin_port_), new_pin_no_);
    if (ImGui::Button("Add")) {
        d.Pin(new_id);
        ReadPin(dev, new_id);                  // its level at once; the mode stays unknown until it is set here
    }
    ImGui::SameLine();
    ImGui::Checkbox("Read every 0.5 s", &pins_autoread_);
    ImGui::SameLine();
    if (ImGui::Button("Read all")) for (const AdapterPin& p : d.pins) if (p.id != ELM_PIN_BOOT0) ReadPin(dev, p.id);

    // the levels of the pins while the window is open
    const double now = GetNowMs();
    if (pins_autoread_ && now - pins_read_ms_ >= kAutoReadMs) {
        pins_read_ms_ = now;
        for (const AdapterPin& p : d.pins) if (p.id != ELM_PIN_BOOT0 && p.busy == 0) ReadPin(dev, p.id);
    }

    int remove_id = -1;
    if (ImGui::BeginTable("Pins", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("Pin", ImGuiTableColumnFlags_WidthFixed, 50.0f);
        ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthFixed, 150.0f);
        ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthFixed, 50.0f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 150.0f);
        ImGui::TableSetupColumn("Adapter says", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (AdapterPin& p : d.pins) {
            if (p.id == ELM_PIN_BOOT0) continue;
            ImGui::PushID(p.id);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(PinName(p.id).c_str());

            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            const int shown = p.pending_mode >= 0 ? p.pending_mode : p.mode;
            if (ImGui::BeginCombo("##mode", shown >= 0 ? CanProtocolElmue::PinOpText(shown) : "(not set here)")) {
                for (ElmPinOp op : kGpioOps)
                    if (ImGui::Selectable(CanProtocolElmue::PinOpText(op), op == p.mode)) SetPin(dev, p.id, op);
                ImGui::EndCombo();
            }

            ImGui::TableNextColumn();
            LevelText(p);

            ImGui::TableNextColumn();
            const bool output = p.mode == ELM_PIN_OUT_LOW || p.mode == ELM_PIN_OUT_HIGH;
            if (output) {
                if (ImGui::SmallButton("Toggle")) SetPin(dev, p.id, p.mode == ELM_PIN_OUT_HIGH ? ELM_PIN_OUT_LOW : ELM_PIN_OUT_HIGH);
                ImGui::SameLine();
            }
            if (ImGui::SmallButton("Read")) ReadPin(dev, p.id);
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove")) remove_id = p.id;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Only from this list: the pin keeps its mode in the adapter");

            ImGui::TableNextColumn();
            if (p.busy > 0) ImGui::TextDisabled("...");
            else if (!p.error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", p.error.c_str());
            else ImGui::TextDisabled("ok");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove_id >= 0)
        d.pins.erase(std::remove_if(d.pins.begin(), d.pins.end(), [&](const AdapterPin& p) { return p.id == remove_id; }), d.pins.end());

    // BOOT0: read its option bit; disabling it writes the option bytes (only on boards that allow it, all channels stopped)
    ImGui::SeparatorText("BOOT0 pin");
    AdapterPin* boot = nullptr;
    for (AdapterPin& p : d.pins) if (p.id == ELM_PIN_BOOT0) boot = &p;
    if (!boot) {
        ImGui::TextDisabled("not read");
    } else if (boot->state < 0) {
        ImGui::TextDisabled(boot->busy ? "reading..." : "?");
    } else {
        ImGui::Text("%s", (boot->state & ELM_PIN_STATE_ENABLED) ? "enabled (the button starts the bootloader)" : "disabled (only the firmware's DFU request starts the bootloader)");
    }
    if (boot && !boot->error.empty() && !boot->busy) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "(%s)", boot->error.c_str());
    }
    if (ImGui::SmallButton("Read##boot0")) ReadPin(dev, ELM_PIN_BOOT0);
    ImGui::SameLine();
    bool any_open = d.channel_open || d.channel_opening;
    for (int c : ChannelSiblings(root)) any_open = any_open || devices_[c].channel_open || devices_[c].channel_opening;
    ImGui::BeginDisabled(any_open || !boot || boot->state < 0 || !(boot->state & ELM_PIN_STATE_ENABLED));
    if (ImGui::SmallButton("Disable BOOT0...")) ImGui::OpenPopup("Disable BOOT0?");
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(any_open ? "Stop all channels first" : "Read the pin first; only an enabled pin can be disabled");
    if (ImGui::BeginPopupModal("Disable BOOT0?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("This writes the option bytes of the processor (a permanent setting).\n"
                               "Afterwards the BOOT0 pin / button no longer starts the bootloader: only the firmware's\n"
                               "DFU request does (it enables the pin again). Boards that do not need it refuse it.");
        if (ImGui::Button("Disable BOOT0", ImVec2(140, 0))) {
            SetPin(dev, ELM_PIN_BOOT0, ELM_PIN_DISABLE);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}
