#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace herorecorder {

constexpr wchar_t kAppCurrentVersion[] = L"3.0.0";
constexpr wchar_t kDefaultUpdateManifestUrl[] =
    L"https://raw.githubusercontent.com/marwan-younis1/HeroRecorder/main/version.json";

struct SemVer {
    int major{0};
    int minor{0};
    int patch{0};
    bool valid{false};
};

struct UpdateAsset {
    std::wstring url;
    std::wstring sha256;
    uint64_t size{0};
};

struct UpdateManifest {
    int schema{0};
    std::wstring version;
    std::wstring channel;
    std::wstring minimumSupported;
    std::wstring notesUrl;
    UpdateAsset installer;
    UpdateAsset portable;
    bool valid{false};
};

enum class UpdateCheckStatus {
    NoUpdate,
    UpdateAvailable,
    UpdateRequired,
    SilentFailure
};

struct UpdateCheckResult {
    UpdateCheckStatus status{UpdateCheckStatus::SilentFailure};
    UpdateManifest manifest;
    bool shouldAnnounce{false};
    std::wstring announcement;
};

enum class DigestCheckResult {
    Match,
    Mismatch,
    NoExpectedDigest,
    FileError
};

struct UpdateDownloadResult {
    bool ok{false};
    bool verified{false};
    bool digestMismatch{false};
    bool noExpectedDigest{false};
    std::wstring savedPath;
    std::wstring message;
};

// Pure semantic version helpers (strict MAJOR.MINOR.PATCH, numeric part-by-part).
bool parse_semver(const std::wstring& text, SemVer& out) noexcept;
int compare_semver(const SemVer& a, const SemVer& b) noexcept;
int compare_version_strings(const std::wstring& a, const std::wstring& b, bool* bothValid = nullptr) noexcept;

// Pure manifest parser (documented fields only) and policy evaluator.
bool parse_update_manifest_json(const std::string& jsonUtf8, UpdateManifest& out);
UpdateCheckResult evaluate_update_manifest(const UpdateManifest& manifest,
                                           const std::wstring& currentVersion,
                                           const std::wstring& skippedVersion,
                                           bool isManual = false);

// SHA-256 verification via Windows CNG (BCrypt).
bool compute_file_sha256(const std::wstring& filePath, std::wstring& outLowerHex);
DigestCheckResult verify_file_sha256(const std::wstring& filePath,
                                     const std::wstring& expectedHex,
                                     std::wstring* actualHexOut = nullptr);

// Single HTTPS GET via WinHTTP (5s connect/receive timeout, no retries, no cookies,
// no redirects past raw.githubusercontent.com). Never touches UI or downloads assets.
UpdateCheckResult check_for_updates(const std::wstring& manifestUrl,
                                    const std::wstring& currentVersion = kAppCurrentVersion,
                                    const std::wstring& skippedVersion = L"",
                                    bool isManual = false);

// Downloads an asset to destFolder, reporting 25/50/75/100 milestones and verifying sha256.
// Deletes the file on digest mismatch. Never executes anything.
UpdateDownloadResult download_update_asset(const UpdateAsset& asset,
                                           const std::wstring& destFolder,
                                           const std::function<void(int percent)>& onMilestone = nullptr);

} // namespace herorecorder
