#include "ui/ui_common.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <ctime>

// Helper: Parse space-separated hexadecimal string into byte array
std::vector<uint8_t> ParseHexPayload(const char* hex_str, size_t max_len) {
    std::vector<uint8_t> result;
    const char* p = hex_str;

    while (*p && result.size() < max_len) {
        while (*p == ' ' || *p == ',' || *p == '\t') p++;
        if (!*p) break;

        char* endptr = nullptr;
        unsigned long val = std::strtoul(p, &endptr, 16);
        if (endptr == p) break;

        result.push_back(static_cast<uint8_t>(val & 0xFF));
        p = endptr;
    }
    return result;
}

// Helper: Format payload into a space-separated hexadecimal string
std::string FormatHexPayload(const CanPayload& data) {
    char buf[256] = {0};
    int offset = 0;
    for (size_t i = 0; i < data.size() && offset < 245; ++i) {
        offset += std::snprintf(buf + offset, sizeof(buf) - offset, "%02X%s",
                                data[i], (i + 1 < data.size()) ? " " : "");
    }
    return std::string(buf);
}

// Helper: Compute an integer rank for CAN frame format flags to allow sorting by frame type
int GetFrameFormatRank(const CanMessage& m) {
    int rank = 0;
    if (m.is_extended) rank |= (1 << 0);
    if (m.is_fd)       rank |= (1 << 1);
    if (m.is_brs)      rank |= (1 << 2);
    if (m.is_rtr)      rank |= (1 << 3);
    return rank;
}

// Helper: Compare two payloads lexicographically (-1 if a < b, 1 if a > b, 0 if equal)
int ComparePayloads(const CanPayload& a, const CanPayload& b) {
    size_t min_len = std::min(a.size(), b.size());
    if (min_len > 0) {
        int cmp = std::memcmp(a.data(), b.data(), min_len);
        if (cmp != 0) return (cmp < 0) ? -1 : 1;
    }
    if (a.size() < b.size()) return -1;
    if (a.size() > b.size()) return 1;
    return 0;
}


// One colour per device number, used wherever a device number is shown
ImVec4 DeviceColor(int dev) {
    static const ImVec4 palette[kMaxDevices] = {
        ImVec4(0.45f, 0.80f, 1.00f, 1.0f), ImVec4(1.00f, 0.75f, 0.35f, 1.0f),
        ImVec4(0.55f, 0.95f, 0.55f, 1.0f), ImVec4(0.95f, 0.55f, 0.85f, 1.0f),
        ImVec4(0.95f, 0.90f, 0.45f, 1.0f), ImVec4(0.70f, 0.65f, 1.00f, 1.0f),
        ImVec4(1.00f, 0.55f, 0.50f, 1.0f), ImVec4(0.60f, 0.90f, 0.85f, 1.0f)
    };
    return palette[(dev >= 0 && dev < kMaxDevices) ? dev : 0];
}

// Human readable list of the gs_usb feature bits an adapter reports
std::string FeatureList(uint32_t features) {
    static const char* const names[] = {
        "Listen-only", "Loopback", "Triple-sample", "One-shot", "HW timestamp",
        "Identify", "User ID", "Pad packets", "CAN FD", "LPC546xx quirk", "Data timing limits", "Termination",
        "Error reporting", "Error state", "Elmue protocol", "USB blobs"
    };
    constexpr size_t kNames = sizeof(names) / sizeof(names[0]);

    std::string text;
    for (size_t i = 0; i < kNames; ++i) {
        if (features & (1u << i)) {
            if (!text.empty()) text += ", ";
            text += names[i];
        }
    }
    const uint32_t others = features & ~((1u << kNames) - 1u);
    if (others) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%s+0x%X", text.empty() ? "" : ", ", others);
        text += buf;
    }
    return text.empty() ? std::string("none") : text;
}

// State of an adapter for the Devices window
const char* DeviceStateText(const DeviceSlot& d, ImVec4& color) {
    if (d.connected && d.channel_open)  { color = ImVec4(0.3f, 1.0f, 0.4f, 1.0f); return "BUS ON"; }
    if (d.channel_opening)              { color = ImVec4(1.0f, 0.85f, 0.3f, 1.0f); return "Starting..."; }
    if (d.connected)                    { color = ImVec4(0.4f, 0.9f, 1.0f, 1.0f); return "Connected, bus off"; }
    if (d.connecting)                   { color = ImVec4(1.0f, 0.85f, 0.3f, 1.0f); return "Connecting..."; }
    color = ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
    return "Disconnected";
}

std::string FormatFrameTime(double page_ms, TimeFormat format, double epoch_base_ms) {
    if (page_ms < 0.0) return std::string();
    char buf[80];
    if (format == TIME_RELATIVE) {
        std::snprintf(buf, sizeof(buf), "%.6f", page_ms / 1000.0);
        return buf;
    }
    // whole microseconds of the Unix time (a double holds them exactly for the next few hundred years)
    const long long us = std::llround((epoch_base_ms + page_ms) * 1000.0);
    long long sec = us / 1000000;
    long long frac = us % 1000000;
    if (frac < 0) { frac += 1000000; --sec; }
    if (format == TIME_EPOCH) {
        std::snprintf(buf, sizeof(buf), "%lld.%06lld", sec, frac);
        return buf;
    }
    const std::time_t t = static_cast<std::time_t>(sec);
    std::tm tmv = {};
    localtime_r(&t, &tmv);
    char date[32];
    std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &tmv);
    std::snprintf(buf, sizeof(buf), "%s.%06lld", date, frac);
    return buf;
}
