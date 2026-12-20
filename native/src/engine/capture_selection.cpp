#include "capture_selection.hpp"

#include <algorithm>
#include <cwctype>
#include <limits>
#include <unordered_set>

namespace herorecorder {

namespace {

std::wstring to_lower_copy(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) {
        out.push_back(static_cast<wchar_t>(std::towlower(static_cast<wint_t>(ch))));
    }
    return out;
}

std::wstring normalize_entry(const std::wstring& raw) {
    std::size_t start = 0;
    std::size_t end = raw.size();

    while (start < end && (std::iswspace(static_cast<wint_t>(raw[start])) || raw[start] == L'"')) {
        ++start;
    }
    while (end > start && (std::iswspace(static_cast<wint_t>(raw[end - 1])) || raw[end - 1] == L'"')) {
        --end;
    }

    if (start >= end) {
        return {};
    }
    return to_lower_copy(raw.substr(start, end - start));
}

std::wstring extract_filename(const std::wstring& lowerPath) {
    const std::size_t pos = lowerPath.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return lowerPath;
    }
    return lowerPath.substr(pos + 1);
}

bool try_parse_decimal_pid(const std::wstring& text, std::uint32_t& outPid) {
    if (text.empty()) {
        return false;
    }
    std::uint64_t value = 0;
    for (wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') {
            return false;
        }
        value = value * 10ULL + static_cast<std::uint64_t>(ch - L'0');
        if (value > static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
            return false;
        }
    }
    outPid = static_cast<std::uint32_t>(value);
    return true;
}

struct ParsedEntry {
    std::wstring text;
    bool hasSeparator{false};
    bool isDecimalPid{false};
    std::uint32_t pid{0};
    bool matched{false};
};

} // namespace

CaptureSelectionResult resolve_capture_selection(
    const std::vector<std::wstring>& selected,
    const std::vector<CaptureCandidate>& running) {

    CaptureSelectionResult result;
    result.checkedCount = selected.size();

    // 1. selected empty -> FullSystemLoopback
    if (selected.empty()) {
        result.scope = CaptureScope::FullSystemLoopback;
        result.fellBackBecauseAllOrNone = true;
        return result;
    }

    // 2. running empty -> FullSystemLoopback
    if (running.empty()) {
        result.scope = CaptureScope::FullSystemLoopback;
        result.fellBackBecauseAllOrNone = true;
        return result;
    }

    // 3. Trim surrounding whitespace and quotes, lowercase, drop empty entries
    std::vector<ParsedEntry> entries;
    entries.reserve(selected.size());
    for (const auto& raw : selected) {
        std::wstring norm = normalize_entry(raw);
        if (norm.empty()) {
            continue;
        }
        ParsedEntry pe;
        pe.hasSeparator = (norm.find(L'\\') != std::wstring::npos || norm.find(L'/') != std::wstring::npos);
        pe.isDecimalPid = try_parse_decimal_pid(norm, pe.pid);
        pe.text = std::move(norm);
        entries.push_back(std::move(pe));
    }

    if (entries.empty()) {
        result.scope = CaptureScope::FullSystemLoopback;
        result.fellBackBecauseAllOrNone = true;
        return result;
    }

    // 4 & 5. Walk running list in its own order, skip pid 0, deduplicate pids at first position
    std::unordered_set<std::uint32_t> distinctRunningPids;
    std::unordered_set<std::uint32_t> seenMatchedPids;
    std::vector<std::uint32_t> matchedPids;

    for (const auto& cand : running) {
        if (cand.processId == 0) {
            continue;
        }
        distinctRunningPids.insert(cand.processId);

        const std::wstring candPathLower = to_lower_copy(cand.exePath);
        const std::wstring candFileLower = extract_filename(candPathLower);

        bool candidateMatched = false;
        for (auto& entry : entries) {
            bool hit = false;
            if (!candPathLower.empty() && entry.text == candPathLower) {
                hit = true;
            } else if (!entry.hasSeparator && !candFileLower.empty() && entry.text == candFileLower) {
                hit = true;
            } else if (entry.isDecimalPid && entry.pid == cand.processId) {
                hit = true;
            }

            if (hit) {
                entry.matched = true;
                candidateMatched = true;
            }
        }

        if (candidateMatched && seenMatchedPids.insert(cand.processId).second) {
            matchedPids.push_back(cand.processId);
        }
    }

    const bool anyUnmatched = std::any_of(entries.begin(), entries.end(),
                                          [](const ParsedEntry& e) { return !e.matched; });

    // 6. Nothing matched -> FullSystemLoopback, hadUnknown true when there were entries
    if (matchedPids.empty()) {
        result.scope = CaptureScope::FullSystemLoopback;
        result.fellBackBecauseAllOrNone = true;
        result.hadUnknown = true;
        return result;
    }

    result.matchedCount = matchedPids.size();
    result.hadUnknown = anyUnmatched;

    // 7. Every distinct running process id matched -> FullSystemLoopback
    if (matchedPids.size() == distinctRunningPids.size()) {
        result.scope = CaptureScope::FullSystemLoopback;
        result.processIds.clear();
        result.fellBackBecauseAllOrNone = true;
        return result;
    }

    // 8. PerApp, ids in running-list order, trimmed to kMaxPerAppClients
    result.scope = CaptureScope::PerApp;
    if (matchedPids.size() > kMaxPerAppClients) {
        matchedPids.resize(kMaxPerAppClients);
        result.capped = true;
    }
    result.processIds = std::move(matchedPids);
    return result;
}

bool per_app_capture_supported(std::uint32_t windowsBuildNumber) noexcept {
    return windowsBuildNumber >= kMinPerAppBuild;
}

const wchar_t* per_app_unavailable_message() noexcept {
    return L"Capturing all system audio; per-app capture is not available on this Windows version.";
}

const wchar_t* per_app_cap_message() noexcept {
    return L"Only the first 6 checked apps are captured.";
}

} // namespace herorecorder
