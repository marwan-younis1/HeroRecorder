#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace herorecorder {

constexpr std::size_t kMaxPerAppClients = 6;
constexpr std::uint32_t kMinPerAppBuild = 19041;

enum class CaptureScope {
    FullSystemLoopback,
    PerApp
};

struct CaptureCandidate {
    std::uint32_t processId{0};
    std::wstring exePath;
    std::wstring displayName;
};

struct CaptureSelectionResult {
    CaptureScope scope{CaptureScope::FullSystemLoopback};
    std::vector<std::uint32_t> processIds;
    std::size_t checkedCount{0};
    std::size_t matchedCount{0};
    bool capped{false};
    bool hadUnknown{false};
    bool fellBackBecauseAllOrNone{false};
};

CaptureSelectionResult resolve_capture_selection(
    const std::vector<std::wstring>& selected,
    const std::vector<CaptureCandidate>& running);

bool per_app_capture_supported(std::uint32_t windowsBuildNumber) noexcept;

const wchar_t* per_app_unavailable_message() noexcept;
const wchar_t* per_app_cap_message() noexcept;

} // namespace herorecorder
