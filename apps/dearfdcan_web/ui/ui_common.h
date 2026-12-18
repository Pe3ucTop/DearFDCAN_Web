#pragma once
// Helpers shared by the windows of the page: hex payloads, sorting, device colours and labels
#include "app_ui.h"
#include "imgui.h"
#include <string>
#include <vector>

// Parses space-separated hexadecimal bytes (at most `max_len`)
std::vector<uint8_t> ParseHexPayload(const char* hex_str, size_t max_len);
// "01 02 03"
std::string FormatHexPayload(const CanPayload& data);
// Rank of the frame format flags, for sorting by type
int GetFrameFormatRank(const CanMessage& m);
// Lexicographic comparison of two payloads (-1, 0, +1)
int ComparePayloads(const CanPayload& a, const CanPayload& b);
// Generic three-way comparison helper returning -1, 0, or +1
template <typename T>
inline int ThreeWayCompare(const T& a, const T& b) {
    if (a < b) return -1;
    if (b < a) return 1;
    return 0;
}

// One colour per device number, used wherever a device number is shown
ImVec4 DeviceColor(int dev);
// Human readable list of the gs_usb feature bits an adapter reports
std::string FeatureList(uint32_t features);
// State of an adapter for the Devices window
const char* DeviceStateText(const DeviceSlot& d, ImVec4& color);
// A frame time as shown in the frame tables: `page_ms` is the page time (ms since the page was loaded, < 0: empty), `epoch_base_ms`
// the Unix time of page time 0. Microseconds in every format; TIME_DATETIME is local time ("2026-12-15 10:21:33.123456").
std::string FormatFrameTime(double page_ms, TimeFormat format, double epoch_base_ms);
