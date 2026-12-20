#include "settings.hpp"
#include "capture_selection.hpp"
#include <windows.h>
#include <shlobj.h>
#include <fstream>
#include <sstream>
#include <iostream>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <chrono>
#include <iomanip>

namespace fs = std::filesystem;

namespace herorecorder {

namespace {

constexpr wchar_t kIniSection[] = L"Settings";
constexpr wchar_t kMigrationFailedMsg[] = L"Settings could not be migrated. Using default settings.";

std::wstring utf8_to_utf16(const std::string& str) {
    if (str.empty()) return {};
    int size = MultiByteToWideChar(CP_UTF8, 0, str.data(), (int)str.size(), nullptr, 0);
    if (size <= 0) return {};
    std::wstring wstr(size, 0);
    MultiByteToWideChar(CP_UTF8, 0, str.data(), (int)str.size(), &wstr[0], size);
    return wstr;
}

// Legacy JSON extraction helpers retained strictly for one-time settings.json -> settings.ini migration.
std::string extract_json_value(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return "";

    pos += needle.length();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == ':' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
        pos++;
    }

    if (pos >= json.size()) return "";

    if (json[pos] == '"') {
        pos++;
        std::string result;
        while (pos < json.size()) {
            if (json[pos] == '\\' && pos + 1 < json.size()) {
                char next = json[pos + 1];
                if (next == '"') result += '"';
                else if (next == '\\') result += '\\';
                else if (next == 'n') result += '\n';
                else if (next == 'r') result += '\r';
                else if (next == 't') result += '\t';
                else { result += next; }
                pos += 2;
            } else if (json[pos] == '"') {
                break;
            } else {
                result += json[pos];
                pos++;
            }
        }
        return result;
    } else {
        size_t end = pos;
        while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != '\r' && json[end] != '\n') {
            end++;
        }
        std::string val = json.substr(pos, end - pos);
        size_t first = val.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return "";
        size_t last = val.find_last_not_of(" \t\r\n");
        return val.substr(first, last - first + 1);
    }
}

bool extract_json_string_array(const std::string& json, const std::string& key, std::vector<std::string>& out) {
    std::string search = "\"" + key + "\"";
    size_t pos = json.find(search);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + search.size());
    if (pos == std::string::npos) return false;
    pos++;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
        pos++;
    }
    if (pos >= json.size() || json[pos] != '[') return false;
    pos++;

    out.clear();
    while (pos < json.size()) {
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n' || json[pos] == ',')) {
            pos++;
        }
        if (pos >= json.size()) {
            return false;
        }
        if (json[pos] == ']') {
            return true;
        }
        if (json[pos] != '"') {
            return false;
        }
        pos++;
        std::string item;
        while (pos < json.size()) {
            if (json[pos] == '\\' && pos + 1 < json.size()) {
                char next = json[pos + 1];
                if (next == '"') item += '"';
                else if (next == '\\') item += '\\';
                else if (next == 'n') item += '\n';
                else if (next == 'r') item += '\r';
                else if (next == 't') item += '\t';
                else { item += next; }
                pos += 2;
            } else if (json[pos] == '"') {
                pos++;
                break;
            } else {
                item += json[pos];
                pos++;
            }
        }
        out.push_back(std::move(item));
    }
    return false;
}

bool load_legacy_json_file(const std::wstring& jsonPath, AppSettings& out) {
    std::ifstream file(fs::path(jsonPath), std::ios::in | std::ios::binary);
    if (!file.is_open()) {
        return false;
    }

    std::stringstream ss;
    ss << file.rdbuf();
    std::string json = ss.str();
    if (json.empty()) {
        return false;
    }

    size_t openBrace = json.find('{');
    size_t closeBrace = json.rfind('}');
    if (openBrace == std::string::npos || closeBrace == std::string::npos || closeBrace <= openBrace) {
        return false;
    }

    std::string val;
    val = extract_json_value(json, "save_path");
    if (!val.empty()) out.savePath = utf8_to_utf16(val);

    val = extract_json_value(json, "mode");
    if (!val.empty()) out.mode = utf8_to_utf16(val);

    val = extract_json_value(json, "format");
    if (!val.empty()) out.format = utf8_to_utf16(val);

    val = extract_json_value(json, "bitrate");
    if (!val.empty()) out.bitrate = utf8_to_utf16(val);

    val = extract_json_value(json, "sample_rate");
    if (!val.empty()) {
        int sr = std::atoi(val.c_str());
        if (sr == 16000 || sr == 22050 || sr == 32000 || sr == 44100 || sr == 48000) {
            out.sampleRate = static_cast<uint32_t>(sr);
        }
    }

    val = extract_json_value(json, "countdown");
    if (!val.empty()) out.countdownSeconds = std::atoi(val.c_str());

    val = extract_json_value(json, "filename_pattern");
    if (!val.empty()) out.filenamePattern = utf8_to_utf16(val);

    val = extract_json_value(json, "hotkey_rec");
    if (!val.empty()) out.hotkeyRec = utf8_to_utf16(val);

    val = extract_json_value(json, "hotkey_pause");
    if (!val.empty()) out.hotkeyPause = utf8_to_utf16(val);

    val = extract_json_value(json, "hotkey_mute");
    if (!val.empty()) out.hotkeyMute = utf8_to_utf16(val);

    val = extract_json_value(json, "hotkey_vol_up");
    if (!val.empty()) out.hotkeyVolUp = utf8_to_utf16(val);

    val = extract_json_value(json, "hotkey_vol_down");
    if (!val.empty()) out.hotkeyVolDown = utf8_to_utf16(val);

    val = extract_json_value(json, "enable_denoise");
    if (!val.empty()) out.enableDenoise = (val == "true" || val == "1");

    val = extract_json_value(json, "denoise_strength");
    if (!val.empty()) out.denoiseStrength = std::clamp(std::atoi(val.c_str()), 0, 100);

    val = extract_json_value(json, "mic_boost");
    if (!val.empty()) out.micBoostDb = std::atoi(val.c_str());

    val = extract_json_value(json, "skip_silence");
    if (!val.empty()) out.skipSilence = (val == "true" || val == "1");

    val = extract_json_value(json, "normalize_audio");
    if (!val.empty()) out.normalizeAudio = (val == "true" || val == "1");

    val = extract_json_value(json, "separate_tracks");
    if (!val.empty()) out.separateTracks = (val == "true" || val == "1");

    val = extract_json_value(json, "auto_open_library");
    if (!val.empty()) out.autoOpenLibrary = (val == "true" || val == "1");

    val = extract_json_value(json, "reveal_in_folder");
    if (!val.empty()) out.revealInFolderAfterSave = (val == "true" || val == "1");

    val = extract_json_value(json, "prompt_open_library");
    if (!val.empty()) out.promptOpenLibrary = (val == "true" || val == "1");

    val = extract_json_value(json, "play_beeps");
    if (!val.empty()) out.playBeeps = (val == "true" || val == "1");

    val = extract_json_value(json, "announce_level_continuously");
    if (!val.empty()) out.announceLevelContinuously = (val == "true" || val == "1");

    val = extract_json_value(json, "confirm_delete");
    if (!val.empty()) out.confirmDelete = (val == "true" || val == "1");

    val = extract_json_value(json, "playback_rate");
    if (!val.empty()) out.libraryPlaybackRate = utf8_to_utf16(val);

    val = extract_json_value(json, "mic_volume");
    if (!val.empty()) out.micVolume = std::clamp(std::atoi(val.c_str()), 0, 200);

    val = extract_json_value(json, "system_volume");
    if (!val.empty()) out.systemVolume = std::clamp(std::atoi(val.c_str()), 0, 200);

    val = extract_json_value(json, "last_mic");
    if (!val.empty()) out.lastMicDevice = utf8_to_utf16(val);

    val = extract_json_value(json, "last_sys");
    if (!val.empty()) out.lastSysDevice = utf8_to_utf16(val);

    std::vector<std::string> rawCaptureApps;
    if (extract_json_string_array(json, "capture_apps", rawCaptureApps)) {
        out.captureApps.clear();
        const size_t limit = std::min(rawCaptureApps.size(), kMaxPerAppClients);
        out.captureApps.reserve(limit);
        for (size_t i = 0; i < limit; ++i) {
            out.captureApps.push_back(utf8_to_utf16(rawCaptureApps[i]));
        }
    }

    val = extract_json_value(json, "library_volume");
    if (!val.empty()) out.libraryVolume = std::atoi(val.c_str());

    val = extract_json_value(json, "per_app_mic_delay_ms");
    if (!val.empty()) out.perAppMicDelayMs = std::clamp(std::atoi(val.c_str()), 0, 500);

    return true;
}

std::wstring to_absolute_path(const std::wstring& path) {
    if (path.empty()) return {};
    std::error_code ec;
    fs::path absPath = fs::absolute(fs::path(path), ec);
    if (!ec && !absPath.empty()) {
        return absPath.wstring();
    }
    return path;
}

std::wstring read_ini_string(const wchar_t* section, const wchar_t* key, const std::wstring& fallback, const std::wstring& iniPath) {
    wchar_t buf[4096]{};
    GetPrivateProfileStringW(section, key, fallback.c_str(), buf, static_cast<DWORD>(std::size(buf)), iniPath.c_str());
    return std::wstring(buf);
}

bool write_ini_string(const wchar_t* section, const wchar_t* key, const std::wstring& value, const std::wstring& iniPath) {
    return WritePrivateProfileStringW(section, key, value.c_str(), iniPath.c_str()) != FALSE;
}

bool write_ini_int(const wchar_t* section, const wchar_t* key, int value, const std::wstring& iniPath) {
    return write_ini_string(section, key, std::to_wstring(value), iniPath);
}

bool write_ini_bool(const wchar_t* section, const wchar_t* key, bool value, const std::wstring& iniPath) {
    return write_ini_string(section, key, value ? L"1" : L"0", iniPath);
}

void announce_migration_failure_once() {
    static std::atomic<bool> announced{false};
    if (!announced.exchange(true, std::memory_order_acq_rel)) {
        OutputDebugStringW(L"HeroRecorder: Settings could not be migrated. Using default settings.\n");
    }
}

std::wstring get_current_date_str() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_s(&tm, &t);
    std::wostringstream oss;
    oss << std::put_time(&tm, L"%Y%m%d");
    return oss.str();
}

std::wstring get_current_time_str() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_s(&tm, &t);
    std::wostringstream oss;
    oss << std::put_time(&tm, L"%H%M%S");
    return oss.str();
}

std::wstring replace_all(std::wstring str, const std::wstring& from, const std::wstring& to) {
    size_t start_pos = 0;
    while ((start_pos = str.find(from, start_pos)) != std::wstring::npos) {
        str.replace(start_pos, from.length(), to);
        start_pos += to.length();
    }
    return str;
}

} // namespace

std::wstring AppSettings::get_default_save_path() {
    PWSTR musicPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music, 0, nullptr, &musicPath)) && musicPath) {
        std::wstring path = std::wstring(musicPath) + L"\\HeroRecorder";
        CoTaskMemFree(musicPath);
        CreateDirectoryW(path.c_str(), nullptr);
        return path;
    }

    PWSTR docPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docPath)) && docPath) {
        std::wstring path = std::wstring(docPath) + L"\\HeroRecorder";
        CoTaskMemFree(docPath);
        CreateDirectoryW(path.c_str(), nullptr);
        return path;
    }

    return L"C:\\HeroRecorder";
}

std::wstring AppSettings::get_preview_dir() {
    std::wstring dir;
    PWSTR localApp = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localApp)) && localApp) {
        dir = std::wstring(localApp) + L"\\HeroRecorder\\temp";
        CoTaskMemFree(localApp);
    } else {
        std::error_code ec;
        fs::path tmp = fs::temp_directory_path(ec);
        if (!ec && !tmp.empty()) {
            dir = (tmp / L"HeroRecorder" / L"preview").wstring();
        } else {
            dir = L"C:\\Windows\\Temp\\HeroRecorder\\preview";
        }
    }
    std::error_code ec;
    fs::create_directories(fs::path(dir), ec);
    return dir;
}

std::wstring AppSettings::get_legacy_settings_file_path() {
    wchar_t exePath[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        std::wstring path(exePath, len);
        size_t lastSlash = path.find_last_of(L"\\/");
        if (lastSlash != std::wstring::npos) {
            return path.substr(0, lastSlash) + L"\\settings.json";
        }
    }
    return L"settings.json";
}

std::wstring AppSettings::get_settings_file_path() {
    PWSTR roamingPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roamingPath)) && roamingPath) {
        std::wstring dir = std::wstring(roamingPath) + L"\\HeroRecorder";
        CoTaskMemFree(roamingPath);
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\settings.ini";
    }

    // Fallback: LocalAppData if Roaming is unexpectedly unavailable
    PWSTR localPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localPath)) && localPath) {
        std::wstring dir = std::wstring(localPath) + L"\\HeroRecorder";
        CoTaskMemFree(localPath);
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\settings.ini";
    }

    wchar_t exePath[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        std::wstring path(exePath, len);
        size_t lastSlash = path.find_last_of(L"\\/");
        if (lastSlash != std::wstring::npos) {
            return path.substr(0, lastSlash) + L"\\settings.ini";
        }
    }
    return L"settings.ini";
}

RecordingPaths AppSettings::resolve_recording_paths(const AppSettings& settings, const std::wstring& customBaseName, bool isPreview) {
    RecordingPaths paths;

    std::wstring ext = L"mp3";
    std::wstring fmtLower = settings.format;
    std::transform(fmtLower.begin(), fmtLower.end(), fmtLower.begin(), ::towlower);
    if (fmtLower == L"aac" || fmtLower == L"m4a") {
        ext = L"m4a";
    } else if (fmtLower == L"wav") {
        ext = L"wav";
    } else {
        ext = L"mp3";
    }

    if (isPreview) {
        std::wstring tempDir = AppSettings::get_preview_dir();
        if (!tempDir.empty() && tempDir.back() != L'\\' && tempDir.back() != L'/') {
            tempDir += L'\\';
        }

        std::wstring base = customBaseName.empty() ? L"preview_test" : customBaseName;
        paths.mainPath = tempDir + base + L"." + ext;
        paths.tempMainWav = (ext == L"wav") ? paths.mainPath : (tempDir + base + L"_temp.wav");
        paths.mainExt = ext;
        return paths;
    }

    std::wstring savePath = settings.savePath.empty() ? AppSettings::get_default_save_path() : settings.savePath;
    {
        std::error_code dirEc;
        fs::create_directories(fs::path(savePath), dirEc);
    }
    if (savePath.back() != L'\\' && savePath.back() != L'/') {
        savePath += L'\\';
    }

    std::wstring pattern = settings.filenamePattern;
    if (pattern.empty()) {
        pattern = L"Rec_{type}_{date}_{time}";
    }
    if (settings.separateTracks && pattern.find(L"{type}") == std::wstring::npos) {
        pattern += L"_{type}";
    }

    std::wstring baseTitle = customBaseName.empty() ? L"HeroRecorder" : customBaseName;
    auto nowTp = std::chrono::system_clock::now();
    std::time_t nowTt = std::chrono::system_clock::to_time_t(nowTp);
    std::tm nowTm{};
    localtime_s(&nowTm, &nowTt);
    wchar_t dateBuf[16]{};
    wchar_t timeBuf[16]{};
    std::wcsftime(dateBuf, std::size(dateBuf), L"%Y%m%d", &nowTm);
    std::wcsftime(timeBuf, std::size(timeBuf), L"%H%M%S", &nowTm);
    std::wstring dateStr(dateBuf);
    std::wstring timeStr(timeBuf);

    std::wstring fn = pattern;
    fn = replace_all(fn, L"{title}", baseTitle);
    fn = replace_all(fn, L"{date}", dateStr);
    fn = replace_all(fn, L"{time}", timeStr);

    RecordMode mode = settings.get_record_mode();
    bool useMic = (mode == RecordMode::MicAndSystem || mode == RecordMode::MicOnly);
    bool useSys = (mode == RecordMode::MicAndSystem || mode == RecordMode::SystemOnly);

    std::wstring mainType = (useMic && useSys) ? L"Mix" : (useMic ? L"Mic" : L"Sys");
    std::wstring mainBase = replace_all(fn, L"{type}", mainType);
    std::wstring micBase = (settings.separateTracks && useMic && useSys) ? replace_all(fn, L"{type}", L"Mic") : L"";
    std::wstring sysBase = (settings.separateTracks && useMic && useSys) ? replace_all(fn, L"{type}", L"Sys") : L"";

    auto path_exists = [](const std::wstring& p) -> bool {
        if (p.empty()) return false;
        std::error_code ec;
        return fs::exists(fs::path(p), ec);
    };

    for (int counter = 1; ; ++counter) {
        std::wstring suffix = (counter == 1) ? L"" : (L" (" + std::to_wstring(counter) + L")");

        std::wstring candMainFn = mainBase + suffix;
        std::wstring candMainPath = savePath + candMainFn + L"." + ext;
        std::wstring candTempMain = (ext == L"wav") ? candMainPath : (savePath + candMainFn + L"_temp.wav");

        std::wstring candMicPath, candSysPath, candTempMic, candTempSys;
        if (settings.separateTracks && useMic && useSys) {
            std::wstring candMicFn = micBase + suffix;
            std::wstring candSysFn = sysBase + suffix;
            candMicPath = savePath + candMicFn + L"." + ext;
            candSysPath = savePath + candSysFn + L"." + ext;
            candTempMic = (ext == L"wav") ? candMicPath : (savePath + candMicFn + L"_temp.wav");
            candTempSys = (ext == L"wav") ? candSysPath : (savePath + candSysFn + L"_temp.wav");
        }

        bool collision = path_exists(candMainPath) || path_exists(candTempMain) ||
                         path_exists(candMicPath) || path_exists(candTempMic) ||
                         path_exists(candSysPath) || path_exists(candTempSys);
        if (!collision || counter >= 9999) {
            paths.mainPath = std::move(candMainPath);
            paths.tempMainWav = std::move(candTempMain);
            paths.micPath = std::move(candMicPath);
            paths.sysPath = std::move(candSysPath);
            paths.tempMicWav = std::move(candTempMic);
            paths.tempSysWav = std::move(candTempSys);
            break;
        }
    }
    paths.mainExt = ext;

    return paths;
}

bool AppSettings::load(const std::wstring& filePath) {
    migrationNotice.clear();
    std::wstring actualPath = to_absolute_path(filePath.empty() ? get_settings_file_path() : filePath);

    std::error_code ec;
    bool iniExists = fs::exists(fs::path(actualPath), ec);

    // One-time migration: if settings.ini does not exist and an old settings.json does,
    // read the JSON once, write settings.ini from it, then rename the old file to settings.json.bak.
    if (!iniExists) {
        std::wstring oldJsonPath;
        fs::path siblingJson = fs::path(actualPath).parent_path() / L"settings.json";
        if (fs::exists(siblingJson, ec)) {
            oldJsonPath = siblingJson.wstring();
        } else if (filePath.empty()) {
            fs::path legacyExeJson = fs::path(get_legacy_settings_file_path());
            if (fs::exists(legacyExeJson, ec)) {
                oldJsonPath = legacyExeJson.wstring();
            }
        }

        if (!oldJsonPath.empty()) {
            AppSettings migrated;
            std::wstring bakPath = oldJsonPath + L".bak";
            if (fs::exists(fs::path(bakPath), ec)) {
                for (int n = 2; ; ++n) {
                    std::wstring candidate = oldJsonPath + L".bak" + std::to_wstring(n);
                    if (!fs::exists(fs::path(candidate), ec)) {
                        bakPath = std::move(candidate);
                        break;
                    }
                }
            }
            bool readOk = load_legacy_json_file(oldJsonPath, migrated);
            bool saveOk = readOk && migrated.save(actualPath);
            bool renameOk = saveOk && (MoveFileExW(oldJsonPath.c_str(), bakPath.c_str(), 0) != FALSE);

            if (readOk && saveOk && renameOk) {
                *this = std::move(migrated);
                migrationNotice.clear();
                return true;
            }

            // Migration failed: keep old JSON untouched, continue with defaults, announce once in plain text.
            if (saveOk && !renameOk) {
                // Remove the newly written INI so migration isn't half-applied, leaving old JSON intact.
                fs::remove(fs::path(actualPath), ec);
            }
            *this = AppSettings{};
            migrationNotice = kMigrationFailedMsg;
            announce_migration_failure_once();
            return false;
        }

        return false;
    }

    // Flush Win32 INI cache for this file so we always read current disk state.
    WritePrivateProfileStringW(nullptr, nullptr, nullptr, actualPath.c_str());

    // String fields via GetPrivateProfileStringW with current values/defaults as fallback
    savePath            = read_ini_string(kIniSection, L"save_path", savePath, actualPath);
    mode                = read_ini_string(kIniSection, L"mode", mode, actualPath);
    format              = read_ini_string(kIniSection, L"format", format, actualPath);
    bitrate             = read_ini_string(kIniSection, L"bitrate", bitrate, actualPath);
    filenamePattern     = read_ini_string(kIniSection, L"filename_pattern", filenamePattern, actualPath);
    hotkeyRec           = read_ini_string(kIniSection, L"hotkey_rec", hotkeyRec, actualPath);
    hotkeyPause         = read_ini_string(kIniSection, L"hotkey_pause", hotkeyPause, actualPath);
    hotkeyMute          = read_ini_string(kIniSection, L"hotkey_mute", hotkeyMute, actualPath);
    hotkeyVolUp         = read_ini_string(kIniSection, L"hotkey_vol_up", hotkeyVolUp, actualPath);
    hotkeyVolDown       = read_ini_string(kIniSection, L"hotkey_vol_down", hotkeyVolDown, actualPath);
    libraryPlaybackRate = read_ini_string(kIniSection, L"playback_rate", libraryPlaybackRate, actualPath);
    lastMicDevice       = read_ini_string(kIniSection, L"last_mic", lastMicDevice, actualPath);
    lastSysDevice       = read_ini_string(kIniSection, L"last_sys", lastSysDevice, actualPath);
    {
        std::wstring rawScope = read_ini_string(kIniSection, L"capture_scope", captureScope, actualPath);
        captureScope = (rawScope == L"apps") ? L"apps" : L"system";
    }
    {
        static const std::wstring kDefaultUpdateUrl =
            L"https://raw.githubusercontent.com/marwan-younis1/HeroRecorder/main/version.json";
        std::wstring loadedUrl = read_ini_string(kIniSection, L"update_manifest_url", updateManifestUrl, actualPath);
        updateManifestUrl = loadedUrl.empty() ? kDefaultUpdateUrl : loadedUrl;
        updateSkippedVersion = read_ini_string(kIniSection, L"update_skipped_version", updateSkippedVersion, actualPath);
    }

    // Integer fields via GetPrivateProfileIntW
    int sr = static_cast<int>(GetPrivateProfileIntW(kIniSection, L"sample_rate", static_cast<INT>(sampleRate), actualPath.c_str()));
    if (sr == 16000 || sr == 22050 || sr == 32000 || sr == 44100 || sr == 48000) {
        sampleRate = static_cast<uint32_t>(sr);
    }

    countdownSeconds = std::clamp(static_cast<int>(GetPrivateProfileIntW(kIniSection, L"countdown", countdownSeconds, actualPath.c_str())), 0, 10);
    denoiseStrength  = std::clamp(static_cast<int>(GetPrivateProfileIntW(kIniSection, L"denoise_strength", denoiseStrength, actualPath.c_str())), 0, 100);
    micBoostDb       = std::clamp(static_cast<int>(GetPrivateProfileIntW(kIniSection, L"mic_boost", micBoostDb, actualPath.c_str())), 0, 30);
    micVolume        = std::clamp(static_cast<int>(GetPrivateProfileIntW(kIniSection, L"mic_volume", micVolume, actualPath.c_str())), 0, 200);
    systemVolume     = std::clamp(static_cast<int>(GetPrivateProfileIntW(kIniSection, L"system_volume", systemVolume, actualPath.c_str())), 0, 200);
    libraryVolume    = std::clamp(static_cast<int>(GetPrivateProfileIntW(kIniSection, L"library_volume", libraryVolume, actualPath.c_str())), 0, 100);
    perAppMicDelayMs = std::clamp(static_cast<int>(GetPrivateProfileIntW(kIniSection, L"per_app_mic_delay_ms", perAppMicDelayMs, actualPath.c_str())), 0, 500);

    // Boolean fields as 0 or 1 via GetPrivateProfileIntW
    enableDenoise             = (GetPrivateProfileIntW(kIniSection, L"enable_denoise", enableDenoise ? 1 : 0, actualPath.c_str()) != 0);
    skipSilence               = (GetPrivateProfileIntW(kIniSection, L"skip_silence", skipSilence ? 1 : 0, actualPath.c_str()) != 0);
    normalizeAudio            = (GetPrivateProfileIntW(kIniSection, L"normalize_audio", normalizeAudio ? 1 : 0, actualPath.c_str()) != 0);
    separateTracks            = (GetPrivateProfileIntW(kIniSection, L"separate_tracks", separateTracks ? 1 : 0, actualPath.c_str()) != 0);
    autoOpenLibrary           = (GetPrivateProfileIntW(kIniSection, L"auto_open_library", autoOpenLibrary ? 1 : 0, actualPath.c_str()) != 0);
    revealInFolderAfterSave   = (GetPrivateProfileIntW(kIniSection, L"reveal_in_folder", revealInFolderAfterSave ? 1 : 0, actualPath.c_str()) != 0);
    promptOpenLibrary         = (GetPrivateProfileIntW(kIniSection, L"prompt_open_library", promptOpenLibrary ? 1 : 0, actualPath.c_str()) != 0);
    playBeeps                 = (GetPrivateProfileIntW(kIniSection, L"play_beeps", playBeeps ? 1 : 0, actualPath.c_str()) != 0);
    announceLevelContinuously = (GetPrivateProfileIntW(kIniSection, L"announce_level_continuously", announceLevelContinuously ? 1 : 0, actualPath.c_str()) != 0);
    confirmDelete             = (GetPrivateProfileIntW(kIniSection, L"confirm_delete", confirmDelete ? 1 : 0, actualPath.c_str()) != 0);

    // Per-app capture list: appcount + app1..app6 (capped at kMaxPerAppClients, ignored past cap).
    // Only overwrite captureApps if appcount key is present so an empty/corrupt INI does not wipe it.
    int rawAppCount = static_cast<int>(GetPrivateProfileIntW(kIniSection, L"appcount", -1, actualPath.c_str()));
    if (rawAppCount >= 0) {
        captureApps.clear();
        const size_t count = std::min(static_cast<size_t>(rawAppCount), kMaxPerAppClients);
        captureApps.reserve(count);
        for (size_t i = 1; i <= count; ++i) {
            std::wstring key = L"app" + std::to_wstring(i);
            std::wstring val = read_ini_string(kIniSection, key.c_str(), L"", actualPath);
            if (!val.empty()) {
                captureApps.push_back(std::move(val));
            }
        }
    }

    return true;
}

bool AppSettings::save(const std::wstring& filePath) const {
    std::wstring actualPath = to_absolute_path(filePath.empty() ? get_settings_file_path() : filePath);
    std::wstring tmpPath = actualPath + L".tmp";

    // Ensure parent directory exists
    size_t lastSlash = actualPath.find_last_of(L"\\/");
    if (lastSlash != std::wstring::npos) {
        std::wstring dir = actualPath.substr(0, lastSlash);
        std::error_code ec;
        fs::create_directories(fs::path(dir), ec);
    }

    // Create fresh UTF-16 LE BOM temp file so Win32 profile API preserves full Unicode cleanly.
    DeleteFileW(tmpPath.c_str());
    {
        std::ofstream bomFile(fs::path(tmpPath), std::ios::out | std::ios::trunc | std::ios::binary);
        if (!bomFile.is_open()) {
            return false;
        }
        const unsigned char bom[2] = { 0xFF, 0xFE };
        bomFile.write(reinterpret_cast<const char*>(bom), 2);
        bomFile.flush();
        if (!bomFile.good()) {
            bomFile.close();
            DeleteFileW(tmpPath.c_str());
            return false;
        }
    }

    const std::wstring effectiveSavePath = savePath.empty() ? get_default_save_path() : savePath;

    bool ok = true;
    ok = ok && write_ini_string(kIniSection, L"save_path", effectiveSavePath, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"mode", mode, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"format", format, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"bitrate", bitrate, tmpPath);
    ok = ok && write_ini_int(kIniSection, L"sample_rate", static_cast<int>(sampleRate), tmpPath);
    ok = ok && write_ini_int(kIniSection, L"countdown", countdownSeconds, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"filename_pattern", filenamePattern, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"hotkey_rec", hotkeyRec, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"hotkey_pause", hotkeyPause, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"hotkey_mute", hotkeyMute, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"hotkey_vol_up", hotkeyVolUp, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"hotkey_vol_down", hotkeyVolDown, tmpPath);
    ok = ok && write_ini_bool(kIniSection, L"enable_denoise", enableDenoise, tmpPath);
    ok = ok && write_ini_int(kIniSection, L"denoise_strength", denoiseStrength, tmpPath);
    ok = ok && write_ini_int(kIniSection, L"mic_boost", micBoostDb, tmpPath);
    ok = ok && write_ini_bool(kIniSection, L"skip_silence", skipSilence, tmpPath);
    ok = ok && write_ini_bool(kIniSection, L"normalize_audio", normalizeAudio, tmpPath);
    ok = ok && write_ini_bool(kIniSection, L"separate_tracks", separateTracks, tmpPath);
    ok = ok && write_ini_bool(kIniSection, L"auto_open_library", autoOpenLibrary, tmpPath);
    ok = ok && write_ini_bool(kIniSection, L"reveal_in_folder", revealInFolderAfterSave, tmpPath);
    ok = ok && write_ini_bool(kIniSection, L"prompt_open_library", promptOpenLibrary, tmpPath);
    ok = ok && write_ini_bool(kIniSection, L"play_beeps", playBeeps, tmpPath);
    ok = ok && write_ini_bool(kIniSection, L"announce_level_continuously", announceLevelContinuously, tmpPath);
    ok = ok && write_ini_bool(kIniSection, L"confirm_delete", confirmDelete, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"playback_rate", libraryPlaybackRate, tmpPath);
    ok = ok && write_ini_int(kIniSection, L"mic_volume", micVolume, tmpPath);
    ok = ok && write_ini_int(kIniSection, L"system_volume", systemVolume, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"last_mic", lastMicDevice, tmpPath);
    ok = ok && write_ini_string(kIniSection, L"last_sys", lastSysDevice, tmpPath);
    ok = ok && write_ini_int(kIniSection, L"library_volume", libraryVolume, tmpPath);
    ok = ok && write_ini_int(kIniSection, L"per_app_mic_delay_ms", std::clamp(perAppMicDelayMs, 0, 500), tmpPath);
    {
        static const std::wstring kDefaultUpdateUrl =
            L"https://raw.githubusercontent.com/marwan-younis1/HeroRecorder/main/version.json";
        const std::wstring& urlToWrite = updateManifestUrl.empty() ? kDefaultUpdateUrl : updateManifestUrl;
        ok = ok && write_ini_string(kIniSection, L"update_manifest_url", urlToWrite, tmpPath);
        ok = ok && write_ini_string(kIniSection, L"update_skipped_version", updateSkippedVersion, tmpPath);
    }

    // Per-app capture scope and list: capture_scope + appcount + app1..app6 in list order
    ok = ok && write_ini_string(kIniSection, L"capture_scope", (captureScope == L"apps") ? L"apps" : L"system", tmpPath);
    const size_t appCount = std::min(captureApps.size(), kMaxPerAppClients);
    ok = ok && write_ini_int(kIniSection, L"appcount", static_cast<int>(appCount), tmpPath);
    for (size_t i = 0; i < appCount; ++i) {
        std::wstring key = L"app" + std::to_wstring(i + 1);
        ok = ok && write_ini_string(kIniSection, key.c_str(), captureApps[i], tmpPath);
    }

    // Flush Win32 INI cache before atomic replace
    WritePrivateProfileStringW(nullptr, nullptr, nullptr, tmpPath.c_str());

    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    std::error_code ec;
    if (fs::exists(fs::path(actualPath), ec)) {
        if (!ReplaceFileW(actualPath.c_str(), tmpPath.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr)) {
            if (!MoveFileExW(tmpPath.c_str(), actualPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                DeleteFileW(tmpPath.c_str());
                return false;
            }
        }
    } else {
        if (!MoveFileExW(tmpPath.c_str(), actualPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmpPath.c_str());
            return false;
        }
    }

    WritePrivateProfileStringW(nullptr, nullptr, nullptr, actualPath.c_str());
    return true;
}

} // namespace herorecorder
