#pragma once

#include <windows.h>
#include <dshow.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <mmsystem.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <sstream>
#include <iostream>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <mutex>

#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "winmm.lib")

namespace herorecorder {

using Microsoft::WRL::ComPtr;

enum class PlayerState {
    Stopped,
    Playing,
    Paused
};

/**
 * @brief Professional C++20 Native Audio Player for Windows.
 * 
 * Supports sample-accurate playback for WAV, MP3, and M4A/AAC via DirectShow COM Filter Graph
 * with automated RAII resource management and complete file handle release.
 */
class NativeMediaPlayer {
public:
    NativeMediaPlayer() = default;
    ~NativeMediaPlayer() {
        close();
    }

    // Non-copyable, movable
    NativeMediaPlayer(const NativeMediaPlayer&) = delete;
    NativeMediaPlayer& operator=(const NativeMediaPlayer&) = delete;
    NativeMediaPlayer(NativeMediaPlayer&& other) noexcept {
        *this = std::move(other);
    }
    NativeMediaPlayer& operator=(NativeMediaPlayer&& other) noexcept {
        if (this != &other) {
            close();
            std::lock_guard<std::mutex> lock(other.mutex_);
            filePath_ = std::move(other.filePath_);
            tempDecodedWavPath_ = std::move(other.tempDecodedWavPath_);
            isOpen_ = other.isOpen_;
            state_ = other.state_;
            useDShow_ = other.useDShow_;
            durationMs_ = other.durationMs_;
            volume_ = other.volume_;
            speed_ = other.speed_;
            pGraph_ = std::move(other.pGraph_);
            pControl_ = std::move(other.pControl_);
            pSeeking_ = std::move(other.pSeeking_);
            pAudio_ = std::move(other.pAudio_);
            pEvent_ = std::move(other.pEvent_);

            other.isOpen_ = false;
            other.state_ = PlayerState::Stopped;
            other.durationMs_ = 0;
        }
        return *this;
    }

    /**
     * @brief Opens an audio file (.wav, .mp3, .m4a) and prepares it for playback.
     * Guaranteed RAII release of any previously opened file handle.
     */
    bool open(const std::wstring& filePath) {
        std::lock_guard<std::mutex> lock(mutex_);
        close_internal();
        filePath_ = filePath;

        // 1. DirectShow Graph initialization (Standard Windows COM Engine)
        auto try_open_dshow = [&](const std::wstring& pathToRender) -> bool {
            release_com_interfaces_internal();
            HRESULT hr = CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER,
                                          IID_PPV_ARGS(&pGraph_));
            if (SUCCEEDED(hr) && pGraph_) {
                hr = pGraph_->RenderFile(pathToRender.c_str(), nullptr);
                if (SUCCEEDED(hr)) {
                    pGraph_.As(&pControl_);
                    pGraph_.As(&pSeeking_);
                    pGraph_.As(&pAudio_);
                    pGraph_.As(&pEvent_);

                    if (pControl_) {
                        if (pSeeking_) {
                            LONGLONG durUnits = 0;
                            if (SUCCEEDED(pSeeking_->GetDuration(&durUnits)) && durUnits > 0) {
                                durationMs_ = static_cast<int>(durUnits / 10000); // 100ns units to ms
                            }
                        }
                        isOpen_ = true;
                        state_ = PlayerState::Stopped;
                        useDShow_ = true;
                        apply_volume_internal(volume_);
                        apply_speed_internal(speed_);
                        return true;
                    }
                }
            }
            release_com_interfaces_internal();
            return false;
        };

        if (try_open_dshow(filePath)) {
            return true;
        }

        // 1b. Media Foundation decode fallback for M4A/AAC (DirectShow lacks an MP4 demuxer on Windows 10/11)
        std::wstring decodedWav;
        if (decode_via_mf_to_temp_wav(filePath, decodedWav)) {
            tempDecodedWavPath_ = decodedWav;
            if (try_open_dshow(tempDecodedWavPath_)) {
                return true;
            }
            std::error_code ec;
            std::filesystem::remove(std::filesystem::path(tempDecodedWavPath_), ec);
            tempDecodedWavPath_.clear();
        }

        // 2. Fallback Engine: Windows MCI for legacy systems
        release_com_interfaces_internal();

        std::wstring alias = L"HeroPlayerAlias";
        std::wostringstream oss;
        oss << L"open \"" << filePath << L"\" type mpegvideo alias " << alias;

        MCIERROR err = mciSendStringW(oss.str().c_str(), nullptr, 0, nullptr);
        if (err != 0) {
            std::wostringstream oss2;
            oss2 << L"open \"" << filePath << L"\" alias " << alias;
            err = mciSendStringW(oss2.str().c_str(), nullptr, 0, nullptr);
            if (err != 0) {
                filePath_.clear();
                return false;
            }
        }

        mciSendStringW(L"set HeroPlayerAlias time format milliseconds", nullptr, 0, nullptr);
        isOpen_ = true;
        state_ = PlayerState::Stopped;
        useDShow_ = false;

        wchar_t buf[128] = {0};
        mciSendStringW(L"status HeroPlayerAlias length", buf, 128, nullptr);
        durationMs_ = _wtoi(buf);

        apply_volume_internal(volume_);
        apply_speed_internal(speed_);
        return true;
    }

    /**
     * @brief Starts or resumes playback.
     */
    bool play() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!isOpen_) return false;

        if (useDShow_ && pControl_) {
            if (durationMs_ > 0 && get_position_internal() >= durationMs_) {
                seek_internal(0);
            }
            HRESULT hr = pControl_->Run();
            if (SUCCEEDED(hr)) {
                state_ = PlayerState::Playing;
                return true;
            }
            return false;
        }

        MCIERROR err = mciSendStringW(L"play HeroPlayerAlias", nullptr, 0, nullptr);
        if (err == 0) {
            state_ = PlayerState::Playing;
            return true;
        }
        return false;
    }

    /**
     * @brief Pauses playback.
     */
    void pause() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!isOpen_) return;

        if (useDShow_ && pControl_) {
            pControl_->Pause();
            state_ = PlayerState::Paused;
            return;
        }
        mciSendStringW(L"pause HeroPlayerAlias", nullptr, 0, nullptr);
        state_ = PlayerState::Paused;
    }

    /**
     * @brief Stops playback and resets position to start.
     */
    void stop() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!isOpen_) return;

        if (useDShow_ && pControl_) {
            pControl_->Stop();
            seek_internal(0);
            state_ = PlayerState::Stopped;
            return;
        }
        mciSendStringW(L"stop HeroPlayerAlias", nullptr, 0, nullptr);
        mciSendStringW(L"seek HeroPlayerAlias to start", nullptr, 0, nullptr);
        state_ = PlayerState::Stopped;
    }

    /**
     * @brief Seeks to an exact millisecond position without UI stutter.
     */
    void seek(int positionMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        seek_internal(positionMs);
    }

    /**
     * @brief Sets playback volume (0 to 100%) mapped to logarithmic decibel scale.
     */
    void set_volume(int volumePercent) {
        std::lock_guard<std::mutex> lock(mutex_);
        volume_ = std::clamp(volumePercent, 0, 100);
        apply_volume_internal(volume_);
    }

    /**
     * @brief Sets playback speed rate multiplier (0.25x to 4.0x).
     */
    void set_speed(float speedMultiplier) {
        std::lock_guard<std::mutex> lock(mutex_);
        speed_ = std::clamp(speedMultiplier, 0.25f, 4.0f);
        apply_speed_internal(speed_);
    }

    /**
     * @brief Returns current playback position in milliseconds.
     */
    int get_position() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return get_position_internal();
    }

    /**
     * @brief Returns total duration in milliseconds.
     */
    int get_duration() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return durationMs_;
    }

    /**
     * @brief Checks if media is actively playing and drains any completion events.
     */
    bool is_playing() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!isOpen_) return false;

        if (useDShow_) {
            if (pEvent_) {
                long evCode = 0;
                LONG_PTR p1 = 0, p2 = 0;
                while (pEvent_->GetEvent(&evCode, &p1, &p2, 0) == S_OK) {
                    pEvent_->FreeEventParams(evCode, p1, p2);
                    if (evCode == EC_COMPLETE) {
                        const_cast<NativeMediaPlayer*>(this)->state_ = PlayerState::Stopped;
                        return false;
                    }
                }
            }
            if (pControl_) {
                OAFilterState st = State_Stopped;
                HRESULT hrState = pControl_->GetState(0, &st);
                if (hrState == S_OK) {
                    if (st == State_Running) {
                        const_cast<NativeMediaPlayer*>(this)->state_ = PlayerState::Playing;
                        return true;
                    } else if (st == State_Paused) {
                        const_cast<NativeMediaPlayer*>(this)->state_ = PlayerState::Paused;
                        return false;
                    } else {
                        const_cast<NativeMediaPlayer*>(this)->state_ = PlayerState::Stopped;
                        return false;
                    }
                }
            }
            return (state_ == PlayerState::Playing);
        }

        wchar_t buf[128] = {0};
        mciSendStringW(L"status HeroPlayerAlias mode", buf, 128, nullptr);
        bool playing = (wcscmp(buf, L"playing") == 0);
        if (!playing && state_ == PlayerState::Playing) {
            const_cast<NativeMediaPlayer*>(this)->state_ = PlayerState::Stopped;
        }
        return playing;
    }

    /**
     * @brief Completely closes and releases all media resources and file handles immediately.
     */
    void close() {
        std::lock_guard<std::mutex> lock(mutex_);
        close_internal();
    }

    std::wstring current_file() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return filePath_;
    }

    PlayerState state() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }

private:
    void close_internal() {
        if (isOpen_) {
            if (useDShow_) {
                if (pControl_) {
                    pControl_->Stop();
                }
                release_com_interfaces_internal();
            } else {
                mciSendStringW(L"close HeroPlayerAlias", nullptr, 0, nullptr);
            }
            isOpen_ = false;
            state_ = PlayerState::Stopped;
            useDShow_ = false;
            durationMs_ = 0;
            filePath_.clear();
        }
        if (!tempDecodedWavPath_.empty()) {
            std::error_code ec;
            std::filesystem::remove(std::filesystem::path(tempDecodedWavPath_), ec);
            tempDecodedWavPath_.clear();
        }
    }

    static bool decode_via_mf_to_temp_wav(const std::wstring& srcPath, std::wstring& outTempWav) {
        outTempWav.clear();
        if (FAILED(MFStartup(MF_VERSION))) return false;
        bool ok = false;
        {
            ComPtr<IMFSourceReader> reader;
            if (SUCCEEDED(MFCreateSourceReaderFromURL(srcPath.c_str(), nullptr, reader.GetAddressOf())) && reader) {
                ComPtr<IMFMediaType> pcmType;
                if (SUCCEEDED(MFCreateMediaType(pcmType.GetAddressOf())) && pcmType) {
                    pcmType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                    pcmType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                    pcmType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                    if (SUCCEEDED(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, pcmType.Get()))) {
                        ComPtr<IMFMediaType> actualType;
                        if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, actualType.GetAddressOf())) && actualType) {
                            uint32_t sr = 48000, ch = 2;
                            actualType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
                            actualType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
                            if (sr > 0 && ch > 0 && ch <= 8) {
                                std::error_code ec;
                                auto tmpDir = std::filesystem::temp_directory_path(ec) / L"HeroRecorder";
                                std::filesystem::create_directories(tmpDir, ec);
                                static std::atomic<uint64_t> s_seq{0};
                                auto tmpFile = tmpDir / (L"play_" + std::to_wstring(GetCurrentProcessId()) +
                                                         L"_" + std::to_wstring(++s_seq) + L".wav");
                                std::ofstream out(tmpFile, std::ios::binary | std::ios::trunc);
                                if (out) {
                                    uint8_t hdr[44]{};
                                    out.write(reinterpret_cast<const char*>(hdr), 44);
                                    uint64_t dataBytes = 0;
                                    bool writeOk = true;
                                    for (;;) {
                                        DWORD flags = 0;
                                        ComPtr<IMFSample> sample;
                                        HRESULT hr = reader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr, sample.GetAddressOf());
                                        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
                                        if (!sample) continue;
                                        ComPtr<IMFMediaBuffer> buf;
                                        if (SUCCEEDED(sample->ConvertToContiguousBuffer(buf.GetAddressOf())) && buf) {
                                            BYTE* ptr = nullptr;
                                            DWORD len = 0;
                                            if (SUCCEEDED(buf->Lock(&ptr, nullptr, &len)) && ptr && len > 0) {
                                                out.write(reinterpret_cast<const char*>(ptr), len);
                                                if (!out.good()) writeOk = false;
                                                dataBytes += len;
                                                buf->Unlock();
                                            }
                                        }
                                        if (!writeOk) break;
                                    }
                                    if (writeOk && dataBytes > 0 && dataBytes <= 0xFFFFFF00ULL) {
                                        uint32_t dataSz32 = static_cast<uint32_t>(dataBytes);
                                        uint32_t riffSz32 = dataSz32 + 36;
                                        uint16_t audioFmt = 1;
                                        uint16_t ch16 = static_cast<uint16_t>(ch);
                                        uint16_t bps16 = 16;
                                        uint16_t blockAlign = static_cast<uint16_t>(ch * 2);
                                        uint32_t byteRate = sr * blockAlign;
                                        uint32_t fmtSz = 16;
                                        out.seekp(0, std::ios::beg);
                                        out.write("RIFF", 4);
                                        out.write(reinterpret_cast<const char*>(&riffSz32), 4);
                                        out.write("WAVEfmt ", 8);
                                        out.write(reinterpret_cast<const char*>(&fmtSz), 4);
                                        out.write(reinterpret_cast<const char*>(&audioFmt), 2);
                                        out.write(reinterpret_cast<const char*>(&ch16), 2);
                                        out.write(reinterpret_cast<const char*>(&sr), 4);
                                        out.write(reinterpret_cast<const char*>(&byteRate), 4);
                                        out.write(reinterpret_cast<const char*>(&blockAlign), 2);
                                        out.write(reinterpret_cast<const char*>(&bps16), 2);
                                        out.write("data", 4);
                                        out.write(reinterpret_cast<const char*>(&dataSz32), 4);
                                        out.flush();
                                        out.close();
                                        if (!out.fail()) {
                                            outTempWav = tmpFile.wstring();
                                            ok = true;
                                        }
                                    } else {
                                        out.close();
                                        std::filesystem::remove(tmpFile, ec);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        MFShutdown();
        return ok;
    }

    void release_com_interfaces_internal() {
        pEvent_.Reset();
        pAudio_.Reset();
        pSeeking_.Reset();
        pControl_.Reset();
        pGraph_.Reset();
    }

    void seek_internal(int positionMs) {
        if (!isOpen_) return;
        if (durationMs_ > 0) {
            positionMs = std::clamp(positionMs, 0, durationMs_);
        } else {
            positionMs = std::max(0, positionMs);
        }

        if (useDShow_ && pSeeking_) {
            LONGLONG posUnits = static_cast<LONGLONG>(positionMs) * 10000;
            pSeeking_->SetPositions(&posUnits, AM_SEEKING_AbsolutePositioning,
                                    nullptr, AM_SEEKING_NoPositioning);
            return;
        }

        std::wostringstream oss;
        oss << L"seek HeroPlayerAlias to " << positionMs;
        mciSendStringW(oss.str().c_str(), nullptr, 0, nullptr);
        if (state_ == PlayerState::Playing) {
            mciSendStringW(L"play HeroPlayerAlias", nullptr, 0, nullptr);
        }
    }

    void apply_volume_internal(int vol) {
        if (!isOpen_) return;
        if (useDShow_ && pAudio_) {
            long dsVol = -10000;
            if (vol > 0) {
                double ratio = static_cast<double>(vol) / 100.0;
                dsVol = static_cast<long>(2000.0 * std::log10(ratio));
                if (dsVol < -10000) dsVol = -10000;
                if (dsVol > 0) dsVol = 0;
            }
            pAudio_->put_Volume(dsVol);
            return;
        }

        int mciVol = vol * 10; // 0 to 1000
        std::wostringstream oss;
        oss << L"setaudio HeroPlayerAlias volume to " << mciVol;
        mciSendStringW(oss.str().c_str(), nullptr, 0, nullptr);
    }

    void apply_speed_internal(float spd) {
        if (!isOpen_) return;
        if (useDShow_ && pSeeking_) {
            pSeeking_->SetRate(spd);
            return;
        }

        int mciSpeed = static_cast<int>(spd * 1000.0f);
        std::wostringstream oss;
        oss << L"set HeroPlayerAlias speed " << mciSpeed;
        mciSendStringW(oss.str().c_str(), nullptr, 0, nullptr);
    }

    int get_position_internal() const {
        if (!isOpen_) return 0;
        if (useDShow_ && pSeeking_) {
            LONGLONG curUnits = 0;
            if (SUCCEEDED(pSeeking_->GetCurrentPosition(&curUnits))) {
                return static_cast<int>(curUnits / 10000);
            }
            return 0;
        }

        wchar_t buf[128] = {0};
        mciSendStringW(L"status HeroPlayerAlias position", buf, 128, nullptr);
        return _wtoi(buf);
    }

    mutable std::mutex mutex_;
    std::wstring filePath_;
    std::wstring tempDecodedWavPath_;
    bool isOpen_{false};
    PlayerState state_{PlayerState::Stopped};
    bool useDShow_{false};
    int durationMs_{0};
    int volume_{70};
    float speed_{1.0f};

    ComPtr<IGraphBuilder> pGraph_;
    ComPtr<IMediaControl> pControl_;
    ComPtr<IMediaSeeking> pSeeking_;
    ComPtr<IBasicAudio> pAudio_;
    ComPtr<IMediaEvent> pEvent_;
};

} // namespace herorecorder
