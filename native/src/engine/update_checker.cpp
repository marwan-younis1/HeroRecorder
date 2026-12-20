#include "update_checker.hpp"

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

namespace fs = std::filesystem;

namespace herorecorder {

namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::wstring to_lower_ascii(std::wstring s) {
    for (auto& ch : s) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    return s;
}

std::wstring trim_ws(const std::wstring& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::iswspace(s[b])) ++b;
    while (e > b && std::iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

// Minimal strict JSON cursor for parsing only the documented update manifest fields.
class JsonReader {
public:
    explicit JsonReader(const std::string& src) : s_(src) {}

    void skip_ws() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool consume(char c) {
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }

    char peek() {
        skip_ws();
        return (pos_ < s_.size()) ? s_[pos_] : '\0';
    }

    bool at_end() {
        skip_ws();
        return pos_ >= s_.size();
    }

    bool parse_string(std::string& out) {
        skip_ws();
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c == '\\') {
                if (pos_ >= s_.size()) return false;
                char esc = s_[pos_++];
                switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > s_.size()) return false;
                    uint32_t cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        char h = s_[pos_++];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                        else return false;
                    }
                    if (cp < 0x80) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default:
                    return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_uint64(uint64_t& out) {
        skip_ws();
        if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
        uint64_t val = 0;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            uint64_t digit = static_cast<uint64_t>(s_[pos_] - '0');
            if (val > (std::numeric_limits<uint64_t>::max() - digit) / 10) return false;
            val = val * 10 + digit;
            ++pos_;
        }
        out = val;
        return true;
    }

    bool skip_value(int depth = 0) {
        if (depth > 16) return false;
        char c = peek();
        if (c == '"') {
            std::string dummy;
            return parse_string(dummy);
        }
        if (c == '{') {
            ++pos_;
            if (consume('}')) return true;
            while (true) {
                std::string k;
                if (!parse_string(k) || !consume(':') || !skip_value(depth + 1)) return false;
                if (consume(',')) continue;
                return consume('}');
            }
        }
        if (c == '[') {
            ++pos_;
            if (consume(']')) return true;
            while (true) {
                if (!skip_value(depth + 1)) return false;
                if (consume(',')) continue;
                return consume(']');
            }
        }
        if (c == 't' && s_.compare(pos_, 4, "true") == 0) { pos_ += 4; return true; }
        if (c == 'f' && s_.compare(pos_, 5, "false") == 0) { pos_ += 5; return true; }
        if (c == 'n' && s_.compare(pos_, 4, "null") == 0) { pos_ += 4; return true; }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            if (c == '-') ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            if (pos_ < s_.size() && s_[pos_] == '.') {
                ++pos_;
                if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
                while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            }
            if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
                ++pos_;
                if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
                if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
                while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            }
            return true;
        }
        return false;
    }

private:
    const std::string& s_;
    size_t pos_{0};
};

bool parse_asset_object(JsonReader& r, UpdateAsset& asset) {
    if (!r.consume('{')) return false;
    if (r.consume('}')) return true;
    while (true) {
        std::string key;
        if (!r.parse_string(key) || !r.consume(':')) return false;
        if (key == "url") {
            std::string v;
            if (!r.parse_string(v)) return false;
            asset.url = utf8_to_wide(v);
        } else if (key == "sha256") {
            std::string v;
            if (!r.parse_string(v)) return false;
            asset.sha256 = to_lower_ascii(trim_ws(utf8_to_wide(v)));
        } else if (key == "size") {
            uint64_t sz = 0;
            if (!r.parse_uint64(sz)) return false;
            asset.size = sz;
        } else {
            if (!r.skip_value()) return false;
        }
        if (r.consume(',')) continue;
        return r.consume('}');
    }
}

bool parse_assets_object(JsonReader& r, UpdateManifest& out) {
    if (!r.consume('{')) return false;
    if (r.consume('}')) return true;
    while (true) {
        std::string key;
        if (!r.parse_string(key) || !r.consume(':')) return false;
        if (key == "installer") {
            if (!parse_asset_object(r, out.installer)) return false;
        } else if (key == "portable") {
            if (!parse_asset_object(r, out.portable)) return false;
        } else {
            if (!r.skip_value()) return false;
        }
        if (r.consume(',')) continue;
        return r.consume('}');
    }
}

struct ScopedWinHttp {
    HINTERNET h{nullptr};
    ScopedWinHttp() = default;
    explicit ScopedWinHttp(HINTERNET handle) : h(handle) {}
    ~ScopedWinHttp() { if (h) WinHttpCloseHandle(h); }
    ScopedWinHttp(const ScopedWinHttp&) = delete;
    ScopedWinHttp& operator=(const ScopedWinHttp&) = delete;
};

bool crack_https_url(const std::wstring& url, std::wstring& host, INTERNET_PORT& port, std::wstring& pathAndQuery) {
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256]{};
    wchar_t pathBuf[2048]{};
    wchar_t extraBuf[1024]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuf));
    uc.lpszExtraInfo = extraBuf;
    uc.dwExtraInfoLength = static_cast<DWORD>(std::size(extraBuf));

    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS || uc.dwHostNameLength == 0) {
        return false;
    }
    host.assign(hostBuf, uc.dwHostNameLength);
    port = uc.nPort;
    pathAndQuery.assign(pathBuf, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0) {
        pathAndQuery.append(extraBuf, uc.dwExtraInfoLength);
    }
    if (pathAndQuery.empty()) pathAndQuery = L"/";
    return true;
}

std::wstring extract_filename_from_url(const std::wstring& url) {
    std::wstring clean = url;
    size_t q = clean.find_first_of(L"?#");
    if (q != std::wstring::npos) clean.resize(q);
    size_t slash = clean.find_last_of(L'/');
    std::wstring name = (slash != std::wstring::npos) ? clean.substr(slash + 1) : clean;
    std::wstring safe;
    for (wchar_t ch : name) {
        if (ch < 0x20 || ch == L'\\' || ch == L'/' || ch == L':' || ch == L'*' || ch == L'?' ||
            ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|') {
            continue;
        }
        safe.push_back(ch);
    }
    if (safe.empty() || safe == L"." || safe == L"..") safe = L"HeroRecorder_Update.bin";
    return safe;
}

} // namespace

bool parse_semver(const std::wstring& text, SemVer& out) noexcept {
    out = SemVer{};
    size_t b = 0;
    size_t e = text.size();
    while (b < e && std::iswspace(text[b])) ++b;
    while (e > b && std::iswspace(text[e - 1])) --e;
    if (b >= e) return false;

    int parts[3]{0, 0, 0};
    int partIdx = 0;
    size_t i = b;
    while (partIdx < 3) {
        if (i >= e || !std::iswdigit(text[i])) return false;
        int64_t val = 0;
        while (i < e && std::iswdigit(text[i])) {
            val = val * 10 + (text[i] - L'0');
            if (val > 999999) return false;
            ++i;
        }
        parts[partIdx] = static_cast<int>(val);
        ++partIdx;
        if (partIdx < 3) {
            if (i >= e || text[i] != L'.') return false;
            ++i;
        }
    }
    if (i != e) return false;

    out.major = parts[0];
    out.minor = parts[1];
    out.patch = parts[2];
    out.valid = true;
    return true;
}

int compare_semver(const SemVer& a, const SemVer& b) noexcept {
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;
    return 0;
}

int compare_version_strings(const std::wstring& a, const std::wstring& b, bool* bothValid) noexcept {
    SemVer sa, sb;
    bool ok = parse_semver(a, sa) && parse_semver(b, sb);
    if (bothValid) *bothValid = ok;
    if (!ok) return 0;
    return compare_semver(sa, sb);
}

bool parse_update_manifest_json(const std::string& jsonUtf8, UpdateManifest& out) {
    out = UpdateManifest{};
    if (jsonUtf8.empty()) return false;

    JsonReader r(jsonUtf8);
    if (!r.consume('{')) return false;

    bool hasSchema = false;
    bool hasVersion = false;
    bool hasAssets = false;

    if (!r.consume('}')) {
        while (true) {
            std::string key;
            if (!r.parse_string(key) || !r.consume(':')) return false;

            if (key == "schema") {
                uint64_t v = 0;
                if (!r.parse_uint64(v) || v > 1000) return false;
                out.schema = static_cast<int>(v);
                hasSchema = true;
            } else if (key == "version") {
                std::string v;
                if (!r.parse_string(v)) return false;
                out.version = trim_ws(utf8_to_wide(v));
                hasVersion = true;
            } else if (key == "channel") {
                std::string v;
                if (!r.parse_string(v)) return false;
                out.channel = trim_ws(utf8_to_wide(v));
            } else if (key == "minimum_supported") {
                std::string v;
                if (!r.parse_string(v)) return false;
                out.minimumSupported = trim_ws(utf8_to_wide(v));
            } else if (key == "notes_url") {
                std::string v;
                if (!r.parse_string(v)) return false;
                out.notesUrl = trim_ws(utf8_to_wide(v));
            } else if (key == "assets") {
                if (!parse_assets_object(r, out)) return false;
                hasAssets = true;
            } else {
                if (!r.skip_value()) return false;
            }

            if (r.consume(',')) continue;
            if (!r.consume('}')) return false;
            break;
        }
    }

    if (!r.at_end()) return false;

    SemVer ver;
    if (!hasSchema || out.schema != 1 || !hasVersion || !parse_semver(out.version, ver) || !hasAssets) {
        out = UpdateManifest{};
        return false;
    }

    out.valid = true;
    return true;
}

UpdateCheckResult evaluate_update_manifest(const UpdateManifest& manifest,
                                           const std::wstring& currentVersion,
                                           const std::wstring& skippedVersion,
                                           bool isManual) {
    UpdateCheckResult res;
    res.status = UpdateCheckStatus::SilentFailure;
    res.shouldAnnounce = false;

    if (!manifest.valid) return res;

    SemVer curVer, manVer;
    if (!parse_semver(currentVersion, curVer) || !parse_semver(manifest.version, manVer)) {
        return res;
    }

    // Check minimum_supported first: running below minimum_supported is a required update.
    SemVer minVer;
    if (!manifest.minimumSupported.empty() && parse_semver(manifest.minimumSupported, minVer)) {
        if (compare_semver(curVer, minVer) < 0) {
            res.status = UpdateCheckStatus::UpdateRequired;
            res.manifest = manifest;
            res.shouldAnnounce = true;
            res.announcement = L"Update required, version " + manifest.version + L".";
            return res;
        }
    }

    if (compare_semver(manVer, curVer) > 0) {
        if (!isManual && !skippedVersion.empty()) {
            bool validSkip = false;
            if (compare_version_strings(manifest.version, skippedVersion, &validSkip) == 0 && validSkip) {
                res.status = UpdateCheckStatus::NoUpdate;
                res.manifest = manifest;
                res.shouldAnnounce = false;
                return res;
            }
        }
        res.status = UpdateCheckStatus::UpdateAvailable;
        res.manifest = manifest;
        res.shouldAnnounce = true;
        res.announcement = L"Update available, version " + manifest.version + L".";
        return res;
    }

    res.status = UpdateCheckStatus::NoUpdate;
    res.manifest = manifest;
    res.shouldAnnounce = false;
    return res;
}

bool compute_file_sha256(const std::wstring& filePath, std::wstring& outLowerHex) {
    outLowerHex.clear();

    std::ifstream file(fs::path(filePath), std::ios::binary);
    if (!file.is_open()) return false;

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        return false;
    }

    DWORD hashObjSize = 0;
    DWORD cbData = 0;
    DWORD hashLen = 0;
    bool ok = false;

    if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjSize),
                          sizeof(hashObjSize), &cbData, 0) >= 0 &&
        BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen),
                          sizeof(hashLen), &cbData, 0) >= 0 &&
        hashObjSize > 0 && hashLen == 32) {
        std::vector<uint8_t> hashObj(hashObjSize);
        if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), hashObjSize, nullptr, 0, 0) >= 0) {
            std::array<char, 65536> buf{};
            bool readOk = true;
            while (file) {
                file.read(buf.data(), static_cast<std::streamsize>(buf.size()));
                std::streamsize got = file.gcount();
                if (got > 0) {
                    if (BCryptHashData(hHash, reinterpret_cast<PUCHAR>(buf.data()),
                                       static_cast<ULONG>(got), 0) < 0) {
                        readOk = false;
                        break;
                    }
                }
            }
            if (readOk && !file.bad()) {
                std::array<uint8_t, 32> digest{};
                if (BCryptFinishHash(hHash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0) {
                    static constexpr wchar_t kHex[] = L"0123456789abcdef";
                    outLowerHex.reserve(64);
                    for (uint8_t b : digest) {
                        outLowerHex.push_back(kHex[b >> 4]);
                        outLowerHex.push_back(kHex[b & 0x0F]);
                    }
                    ok = true;
                }
            }
            BCryptDestroyHash(hHash);
            hHash = nullptr;
        }
    }

    if (hHash) BCryptDestroyHash(hHash);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    return ok;
}

DigestCheckResult verify_file_sha256(const std::wstring& filePath,
                                     const std::wstring& expectedHex,
                                     std::wstring* actualHexOut) {
    std::wstring expected = to_lower_ascii(trim_ws(expectedHex));
    if (expected.empty()) {
        return DigestCheckResult::NoExpectedDigest;
    }

    std::wstring actual;
    if (!compute_file_sha256(filePath, actual)) {
        return DigestCheckResult::FileError;
    }
    if (actualHexOut) *actualHexOut = actual;

    return (actual == expected) ? DigestCheckResult::Match : DigestCheckResult::Mismatch;
}

UpdateCheckResult check_for_updates(const std::wstring& manifestUrl,
                                    const std::wstring& currentVersion,
                                    const std::wstring& skippedVersion,
                                    bool isManual) {
    UpdateCheckResult failure;
    failure.status = UpdateCheckStatus::SilentFailure;
    failure.shouldAnnounce = false;

    std::wstring url = trim_ws(manifestUrl);
    if (url.empty()) url = kDefaultUpdateManifestUrl;

    std::wstring host, pathAndQuery;
    INTERNET_PORT port = 0;
    if (!crack_https_url(url, host, port, pathAndQuery)) {
        return failure;
    }

    ScopedWinHttp hSession(WinHttpOpen(L"HeroRecorder/3.0.0",
                                       WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, 0));
    if (!hSession.h) return failure;

    // 5-second connect and receive timeouts, no retries.
    WinHttpSetTimeouts(hSession.h, 5000, 5000, 5000, 5000);

    ScopedWinHttp hConnect(WinHttpConnect(hSession.h, host.c_str(), port, 0));
    if (!hConnect.h) return failure;

    ScopedWinHttp hRequest(WinHttpOpenRequest(hConnect.h, L"GET", pathAndQuery.c_str(),
                                              nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              WINHTTP_FLAG_SECURE));
    if (!hRequest.h) return failure;

    // Disable cookies and automatic redirects (no redirects past raw.githubusercontent.com).
    DWORD disableFlags = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS;
    if (!WinHttpSetOption(hRequest.h, WINHTTP_OPTION_DISABLE_FEATURE, &disableFlags, sizeof(disableFlags))) {
        return failure;
    }

    if (!WinHttpSendRequest(hRequest.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest.h, nullptr)) {
        return failure;
    }

    DWORD statusCode = 0;
    DWORD statusLen = sizeof(statusCode);
    if (!WinHttpQueryHeaders(hRequest.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusLen, WINHTTP_NO_HEADER_INDEX) ||
        statusCode != 200) {
        return failure;
    }

    constexpr size_t kMaxManifestBytes = 256 * 1024;
    std::string body;
    body.reserve(4096);
    while (true) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest.h, &avail)) return failure;
        if (avail == 0) break;
        if (avail > kMaxManifestBytes - body.size()) return failure;
        size_t oldSz = body.size();
        body.resize(oldSz + avail);
        DWORD readBytes = 0;
        if (!WinHttpReadData(hRequest.h, body.data() + oldSz, avail, &readBytes)) return failure;
        body.resize(oldSz + readBytes);
        if (readBytes == 0) break;
    }

    UpdateManifest manifest;
    if (!parse_update_manifest_json(body, manifest)) {
        return failure;
    }

    return evaluate_update_manifest(manifest, currentVersion, skippedVersion, isManual);
}

UpdateDownloadResult download_update_asset(const UpdateAsset& asset,
                                           const std::wstring& destFolder,
                                           const std::function<void(int percent)>& onMilestone) {
    UpdateDownloadResult res;

    std::wstring host, pathAndQuery;
    INTERNET_PORT port = 0;
    if (asset.url.empty() || !crack_https_url(asset.url, host, port, pathAndQuery)) {
        res.message = L"Download failed.";
        return res;
    }

    std::error_code ec;
    fs::path dirPath(destFolder);
    fs::create_directories(dirPath, ec);
    fs::path outPath = dirPath / extract_filename_from_url(asset.url);
    res.savedPath = outPath.wstring();

    ScopedWinHttp hSession(WinHttpOpen(L"HeroRecorder/3.0.0",
                                       WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, 0));
    if (!hSession.h) {
        res.message = L"Download failed.";
        return res;
    }

    WinHttpSetTimeouts(hSession.h, 10000, 10000, 15000, 15000);

    ScopedWinHttp hConnect(WinHttpConnect(hSession.h, host.c_str(), port, 0));
    if (!hConnect.h) {
        res.message = L"Download failed.";
        return res;
    }

    ScopedWinHttp hRequest(WinHttpOpenRequest(hConnect.h, L"GET", pathAndQuery.c_str(),
                                              nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              WINHTTP_FLAG_SECURE));
    if (!hRequest.h) {
        res.message = L"Download failed.";
        return res;
    }

    DWORD disableCookies = WINHTTP_DISABLE_COOKIES;
    if (!WinHttpSetOption(hRequest.h, WINHTTP_OPTION_DISABLE_FEATURE, &disableCookies, sizeof(disableCookies))) {
        res.message = L"Download failed.";
        return res;
    }

    // Allow HTTPS-only redirects (GitHub release assets redirect to objects.githubusercontent.com).
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    if (!WinHttpSetOption(hRequest.h, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy))) {
        res.message = L"Download failed.";
        return res;
    }

    if (!WinHttpSendRequest(hRequest.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest.h, nullptr)) {
        res.message = L"Download failed.";
        return res;
    }

    DWORD statusCode = 0;
    DWORD statusLen = sizeof(statusCode);
    if (!WinHttpQueryHeaders(hRequest.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusLen, WINHTTP_NO_HEADER_INDEX) ||
        statusCode != 200) {
        res.message = L"Download failed.";
        return res;
    }

    uint64_t totalBytes = asset.size;
    wchar_t clBuf[64]{};
    DWORD clLen = sizeof(clBuf);
    if (WinHttpQueryHeaders(hRequest.h, WINHTTP_QUERY_CONTENT_LENGTH,
                            WINHTTP_HEADER_NAME_BY_INDEX, clBuf, &clLen, WINHTTP_NO_HEADER_INDEX)) {
        uint64_t headerLen = _wcstoui64(clBuf, nullptr, 10);
        if (headerLen > 0) totalBytes = headerLen;
    }

    std::ofstream outFile(outPath, std::ios::binary | std::ios::trunc);
    if (!outFile.is_open()) {
        res.message = L"Download failed, could not create file.";
        return res;
    }

    std::array<char, 65536> buf{};
    uint64_t downloaded = 0;
    int nextMilestone = 25;
    bool ioOk = true;

    while (true) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest.h, &avail)) { ioOk = false; break; }
        if (avail == 0) break;
        DWORD toRead = static_cast<DWORD>(std::min<DWORD>(avail, static_cast<DWORD>(buf.size())));
        DWORD got = 0;
        if (!WinHttpReadData(hRequest.h, buf.data(), toRead, &got)) { ioOk = false; break; }
        if (got == 0) break;
        outFile.write(buf.data(), static_cast<std::streamsize>(got));
        if (!outFile.good()) { ioOk = false; break; }
        downloaded += got;

        if (totalBytes > 0 && onMilestone) {
            int pct = static_cast<int>((downloaded * 100) / totalBytes);
            while (nextMilestone <= 75 && pct >= nextMilestone) {
                onMilestone(nextMilestone);
                nextMilestone += 25;
            }
        }
    }

    outFile.flush();
    if (!outFile.good()) ioOk = false;
    outFile.close();
    if (outFile.fail()) ioOk = false;

    if (!ioOk || downloaded == 0) {
        DeleteFileW(res.savedPath.c_str());
        res.message = L"Download failed.";
        return res;
    }

    if (onMilestone) {
        while (nextMilestone <= 100) {
            onMilestone(nextMilestone);
            nextMilestone += 25;
        }
    }

    DigestCheckResult digestRes = verify_file_sha256(res.savedPath, asset.sha256);
    if (digestRes == DigestCheckResult::Match) {
        res.ok = true;
        res.verified = true;
        res.message = L"Download complete and verified.";
    } else if (digestRes == DigestCheckResult::NoExpectedDigest) {
        res.ok = true;
        res.verified = false;
        res.noExpectedDigest = true;
        res.message = L"Download could not be verified.";
    } else {
        DeleteFileW(res.savedPath.c_str());
        res.ok = false;
        res.digestMismatch = true;
        res.message = L"Download damaged, file deleted.";
    }

    return res;
}

} // namespace herorecorder
