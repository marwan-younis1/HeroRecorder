#pragma once

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <cstdint>
#include <algorithm>
#include <iostream>
#include "audio_types.hpp"
#include "wav_writer.hpp"
#include "resampler.hpp"

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "propsys.lib")

namespace herorecorder {

using Microsoft::WRL::ComPtr;

enum class NativeContainerFormat {
    MP3,
    AAC,
    WAV
};

struct OutputFormatDecision {
    std::wstring actualExt;
    bool fellBack{false};
};

inline OutputFormatDecision decide_output_format(const std::wstring& requestedExt, bool encoderAvailable) {
    std::wstring ext = requestedExt;
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    if (ext == L"wav") {
        return {L"wav", false};
    }
    if ((ext == L"mp3" || ext == L"aac" || ext == L"m4a") && encoderAvailable) {
        return {ext, false};
    }
    return {L"wav", true};
}

class MfAudioWriter {
public:
    MfAudioWriter() = default;
    ~MfAudioWriter() {
        close();
    }

    MfAudioWriter(MfAudioWriter&& other) noexcept
        : isOpen_(other.isOpen_),
          mfStarted_(other.mfStarted_),
          filePath_(std::move(other.filePath_)),
          format_(other.format_),
          sampleRate_(other.sampleRate_),
          encoderSampleRate_(other.encoderSampleRate_),
          channels_(other.channels_),
          bitrateKbps_(other.bitrateKbps_),
          totalFramesWritten_(other.totalFramesWritten_),
          streamIndex_(other.streamIndex_),
          wavWriter_(std::move(other.wavWriter_)),
          sinkWriter_(std::move(other.sinkWriter_)),
          resampler_(std::move(other.resampler_)),
          resampleBuffer_(std::move(other.resampleBuffer_)),
          pcmBuffer_(std::move(other.pcmBuffer_)) {
        other.isOpen_ = false;
        other.mfStarted_ = false;
        other.totalFramesWritten_ = 0;
    }

    MfAudioWriter& operator=(MfAudioWriter&& other) noexcept {
        if (this != &other) {
            close();
            isOpen_ = other.isOpen_;
            mfStarted_ = other.mfStarted_;
            filePath_ = std::move(other.filePath_);
            format_ = other.format_;
            sampleRate_ = other.sampleRate_;
            encoderSampleRate_ = other.encoderSampleRate_;
            channels_ = other.channels_;
            bitrateKbps_ = other.bitrateKbps_;
            totalFramesWritten_ = other.totalFramesWritten_;
            streamIndex_ = other.streamIndex_;
            wavWriter_ = std::move(other.wavWriter_);
            sinkWriter_ = std::move(other.sinkWriter_);
            resampler_ = std::move(other.resampler_);
            resampleBuffer_ = std::move(other.resampleBuffer_);
            pcmBuffer_ = std::move(other.pcmBuffer_);

            other.isOpen_ = false;
            other.mfStarted_ = false;
            other.totalFramesWritten_ = 0;
        }
        return *this;
    }

    bool open(const std::wstring& filePath,
              NativeContainerFormat format,
              uint32_t sampleRate = 48000,
              uint32_t channels = 2,
              uint32_t bitrateKbps = 192) {
        close();

        filePath_ = filePath;
        format_ = format;
        sampleRate_ = (sampleRate >= 16000 && sampleRate <= 48000) ? sampleRate : 48000;
        channels_ = (channels == 1) ? 1 : 2;
        bitrateKbps_ = (bitrateKbps >= 64 && bitrateKbps <= 320) ? bitrateKbps : 192;
        totalFramesWritten_ = 0;

        // 1. WAV Container: Instantaneous RIFF WAV writer
        if (format_ == NativeContainerFormat::WAV) {
            bool ok = wavWriter_.open(filePath_, sampleRate_, static_cast<uint16_t>(channels_), false);
            isOpen_ = ok;
            return ok;
        }

        // 2. MP3 / AAC Container: Windows Media Foundation Real-Time IMFSinkWriter
        HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
        if (FAILED(hr)) {
            return false;
        }
        mfStarted_ = true;

        ComPtr<IMFAttributes> attributes;
        hr = MFCreateAttributes(&attributes, 3);
        if (SUCCEEDED(hr) && attributes) {
            attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            attributes->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
            attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        }

        hr = MFCreateSinkWriterFromURL(filePath.c_str(), nullptr, attributes.Get(), &sinkWriter_);
        if (FAILED(hr) || !sinkWriter_) {
            close();
            return false;
        }

        // Find matching output type using Media Foundation transcode enumeration
        GUID subType = (format_ == NativeContainerFormat::AAC) ? MFAudioFormat_AAC : MFAudioFormat_MP3;
        ComPtr<IMFMediaType> mediaTypeOut;

        ComPtr<IMFCollection> pCollection;
        hr = MFTranscodeGetAudioOutputAvailableTypes(subType, MFT_ENUM_FLAG_ALL, nullptr, &pCollection);
        if (SUCCEEDED(hr) && pCollection) {
            DWORD count = 0;
            pCollection->GetElementCount(&count);
            ComPtr<IMFMediaType> fallbackType;

            for (DWORD i = 0; i < count; ++i) {
                ComPtr<IUnknown> punk;
                if (SUCCEEDED(pCollection->GetElement(i, &punk)) && punk) {
                    ComPtr<IMFMediaType> t;
                    if (SUCCEEDED(punk.As(&t))) {
                        UINT32 ch = 0, sr = 0, bps = 0;
                        t->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
                        t->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
                        t->GetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &bps);

                        if (ch == channels_ && sr == sampleRate_) {
                            mediaTypeOut = t;
                            if (bps == (bitrateKbps_ * 1000) / 8) {
                                break;
                            }
                        } else if (ch == channels_ && !fallbackType) {
                            fallbackType = t;
                        }
                    }
                }
            }

            if (!mediaTypeOut && fallbackType) {
                mediaTypeOut = fallbackType;
            }
        }

        if (!mediaTypeOut) {
            hr = MFCreateMediaType(&mediaTypeOut);
            if (FAILED(hr) || !mediaTypeOut) {
                close();
                return false;
            }

            mediaTypeOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            mediaTypeOut->SetGUID(MF_MT_SUBTYPE, subType);

            uint32_t bytesPerSec = (bitrateKbps_ * 1000) / 8;
            if (format_ == NativeContainerFormat::AAC) {
                if (bytesPerSec <= 13000) bytesPerSec = 12000;
                else if (bytesPerSec <= 17000) bytesPerSec = 16000;
                else if (bytesPerSec <= 21000) bytesPerSec = 20000;
                else bytesPerSec = 24000;
            }
            mediaTypeOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, bytesPerSec);
            mediaTypeOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels_);
            mediaTypeOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, sampleRate_);
            mediaTypeOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            mediaTypeOut->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, channels_ * 2);
        }

        hr = sinkWriter_->AddStream(mediaTypeOut.Get(), &streamIndex_);
        if (FAILED(hr)) {
            close();
            return false;
        }

        // Determine actual sample rate and channel count negotiated for the encoder
        UINT32 encoderSr = sampleRate_;
        UINT32 encoderChannels = channels_;
        mediaTypeOut->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &encoderSr);
        mediaTypeOut->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &encoderChannels);
        encoderSampleRate_ = encoderSr;

        // Configure Input Uncompressed 16-bit PCM Media Type
        ComPtr<IMFMediaType> mediaTypeIn;
        hr = MFCreateMediaType(&mediaTypeIn);
        if (FAILED(hr) || !mediaTypeIn) {
            close();
            return false;
        }

        mediaTypeIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        mediaTypeIn->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        mediaTypeIn->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, encoderChannels);
        mediaTypeIn->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, encoderSr);
        mediaTypeIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        mediaTypeIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, encoderChannels * 2);
        mediaTypeIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, encoderSr * encoderChannels * 2);

        hr = sinkWriter_->SetInputMediaType(streamIndex_, mediaTypeIn.Get(), nullptr);
        if (FAILED(hr)) {
            close();
            return false;
        }

        hr = sinkWriter_->BeginWriting();
        if (FAILED(hr)) {
            close();
            return false;
        }

        if (sampleRate_ != encoderSampleRate_) {
            resampler_.reset(sampleRate_, encoderSampleRate_, static_cast<uint16_t>(channels_));
        }

        isOpen_ = true;
        pcmBuffer_.reserve(encoderSampleRate_ * channels_);
        return true;
    }

    bool write_frames(const float* stereoOrMonoSamples, uint32_t frameCount) {
        if (!isOpen_ || frameCount == 0 || !stereoOrMonoSamples) {
            return false;
        }

        if (format_ == NativeContainerFormat::WAV) {
            bool ok = wavWriter_.write_frames(stereoOrMonoSamples, frameCount);
            if (ok) totalFramesWritten_ += frameCount;
            return ok;
        }

        if (!sinkWriter_) return false;

        const float* inputPtr = stereoOrMonoSamples;
        uint32_t framesToWrite = frameCount;

        if (sampleRate_ != encoderSampleRate_) {
            resampler_.process(stereoOrMonoSamples, frameCount, resampleBuffer_);
            framesToWrite = static_cast<uint32_t>(resampleBuffer_.size() / channels_);
            inputPtr = resampleBuffer_.data();
            if (framesToWrite == 0) return true;
        }

        size_t sampleCount = static_cast<size_t>(framesToWrite) * channels_;
        pcmBuffer_.resize(sampleCount);

        for (size_t i = 0; i < sampleCount; ++i) {
            float s = inputPtr[i];
            if (!std::isfinite(s)) s = 0.0f;
            float val = std::clamp(s, -1.0f, 1.0f);
            int32_t pcmVal = static_cast<int32_t>(val * 32767.0f);
            pcmBuffer_[i] = static_cast<int16_t>(std::clamp(pcmVal, -32768, 32767));
        }

        DWORD byteCount = static_cast<DWORD>(sampleCount * sizeof(int16_t));

        ComPtr<IMFMediaBuffer> mediaBuffer;
        HRESULT hr = MFCreateMemoryBuffer(byteCount, &mediaBuffer);
        if (FAILED(hr) || !mediaBuffer) {
            return false;
        }

        BYTE* pData = nullptr;
        hr = mediaBuffer->Lock(&pData, nullptr, nullptr);
        if (FAILED(hr) || !pData) {
            return false;
        }

        std::memcpy(pData, pcmBuffer_.data(), byteCount);
        mediaBuffer->Unlock();
        hr = mediaBuffer->SetCurrentLength(byteCount);
        if (FAILED(hr)) {
            return false;
        }

        ComPtr<IMFSample> sample;
        hr = MFCreateSample(&sample);
        if (FAILED(hr) || !sample) {
            return false;
        }

        hr = sample->AddBuffer(mediaBuffer.Get());
        if (FAILED(hr)) {
            return false;
        }

        uint32_t encRate = (encoderSampleRate_ > 0) ? encoderSampleRate_ : sampleRate_;
        if (encRate == 0) encRate = 48000;
        LONGLONG sampleTimeHns = (static_cast<LONGLONG>(totalFramesWritten_) * 10000000LL) / encRate;
        LONGLONG durationHns = (static_cast<LONGLONG>(framesToWrite) * 10000000LL) / encRate;

        sample->SetSampleTime(sampleTimeHns);
        sample->SetSampleDuration(durationHns);

        hr = sinkWriter_->WriteSample(streamIndex_, sample.Get());
        if (SUCCEEDED(hr)) {
            totalFramesWritten_ += framesToWrite;
            return true;
        }

        return false;
    }

    bool finalize_and_close() {
        bool ok = true;
        if (format_ == NativeContainerFormat::WAV) {
            wavWriter_.close();
        } else if (sinkWriter_) {
            if (isOpen_) {
                HRESULT hr = sinkWriter_->Finalize();
                if (FAILED(hr)) {
                    std::wcerr << L"[MfAudioWriter] Finalize failed (HRESULT=0x" << std::hex << hr << std::dec << L")\n";
                    ok = false;
                }
            }
            sinkWriter_.Reset();
        }

        isOpen_ = false;
        totalFramesWritten_ = 0;

        if (mfStarted_) {
            MFShutdown();
            mfStarted_ = false;
        }
        return ok;
    }

    void close() {
        finalize_and_close();
    }

    static bool is_encoder_available(NativeContainerFormat format) {
        if (format == NativeContainerFormat::WAV) {
            return true;
        }
        HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
        if (FAILED(hr)) {
            return false;
        }
        GUID subType = (format == NativeContainerFormat::AAC) ? MFAudioFormat_AAC : MFAudioFormat_MP3;
        bool available = false;
        {
            ComPtr<IMFCollection> pCollection;
            hr = MFTranscodeGetAudioOutputAvailableTypes(subType, MFT_ENUM_FLAG_ALL, nullptr, &pCollection);
            if (SUCCEEDED(hr) && pCollection) {
                DWORD count = 0;
                if (SUCCEEDED(pCollection->GetElementCount(&count)) && count > 0) {
                    available = true;
                }
            }
        }
        MFShutdown();
        return available;
    }

    static bool convert_wav_to_compressed(const std::wstring& wavPath,
                                          const std::wstring& outCompressedPath,
                                          NativeContainerFormat format,
                                          uint32_t bitrateKbps = 192) {
        if (format == NativeContainerFormat::WAV) {
            return true;
        }

        FILE* f = nullptr;
        errno_t err = _wfopen_s(&f, wavPath.c_str(), L"rb");
        if (err != 0 || !f) {
            std::wcerr << L"[MfAudioWriter] Failed to open WAV for conversion: " << wavPath << L"\n";
            return false;
        }

        // Parse RIFF/WAVE header without assuming a fixed 44-byte layout
        char riffHeader[12]{};
        if (std::fread(riffHeader, sizeof(riffHeader), 1, f) != 1 ||
            std::memcmp(riffHeader, "RIFF", 4) != 0 ||
            std::memcmp(riffHeader + 8, "WAVE", 4) != 0) {
            std::fclose(f);
            std::wcerr << L"[MfAudioWriter] Invalid RIFF/WAVE header: " << wavPath << L"\n";
            return false;
        }

        bool foundFmt = false;
        bool foundData = false;
        uint16_t audioFormat = 0;
        uint16_t channels = 0;
        uint32_t sampleRate = 0;
        uint16_t bitsPerSample = 0;
        uint64_t dataBytesRemaining = 0;
        bool boundedData = false;

        while (!foundData) {
            char chunkId[4]{};
            uint32_t chunkSize = 0;
            if (std::fread(chunkId, 4, 1, f) != 1 ||
                std::fread(&chunkSize, sizeof(uint32_t), 1, f) != 1) {
                break;
            }

            if (std::memcmp(chunkId, "fmt ", 4) == 0) {
                if (chunkSize < 16) {
                    std::fclose(f);
                    return false;
                }
                uint8_t fmtBuf[16]{};
                if (std::fread(fmtBuf, 16, 1, f) != 1) {
                    std::fclose(f);
                    return false;
                }
                std::memcpy(&audioFormat, fmtBuf + 0, 2);
                std::memcpy(&channels, fmtBuf + 2, 2);
                std::memcpy(&sampleRate, fmtBuf + 4, 4);
                std::memcpy(&bitsPerSample, fmtBuf + 14, 2);
                foundFmt = true;

                int64_t extra = static_cast<int64_t>(chunkSize) - 16 + (chunkSize & 1);
                if (extra > 0 && _fseeki64(f, extra, SEEK_CUR) != 0) {
                    std::fclose(f);
                    return false;
                }
            } else if (std::memcmp(chunkId, "data", 4) == 0) {
                foundData = true;
                if (chunkSize != 0xFFFFFFFFu) {
                    boundedData = true;
                    dataBytesRemaining = static_cast<uint64_t>(chunkSize);
                }
            } else {
                int64_t skip = static_cast<int64_t>(chunkSize) + (chunkSize & 1);
                if (skip > 0 && _fseeki64(f, skip, SEEK_CUR) != 0) {
                    std::fclose(f);
                    return false;
                }
            }
        }

        if (!foundFmt || !foundData || (channels != 1 && channels != 2) || sampleRate == 0) {
            std::fclose(f);
            std::wcerr << L"[MfAudioWriter] Missing fmt/data chunk in WAV: " << wavPath << L"\n";
            return false;
        }

        bool isFloat = (audioFormat == 3);

        MfAudioWriter writer;
        if (!writer.open(outCompressedPath, format, sampleRate, channels, bitrateKbps)) {
            std::fclose(f);
            std::wcerr << L"[MfAudioWriter] Failed to open output writer: " << outCompressedPath << L"\n";
            return false;
        }

        constexpr size_t kBatchFrames = 4096;
        size_t samplesPerBatch = kBatchFrames * channels;
        std::vector<float> floatBuffer(samplesPerBatch);
        bool writeOk = true;

        auto next_read_bytes = [&](size_t maxBytes) -> size_t {
            if (!boundedData) return maxBytes;
            if (dataBytesRemaining == 0) return 0;
            return static_cast<size_t>(std::min<uint64_t>(dataBytesRemaining, maxBytes));
        };

        if (isFloat && bitsPerSample == 32) {
            while (true) {
                size_t toReadBytes = next_read_bytes(samplesPerBatch * sizeof(float));
                size_t toReadSamples = toReadBytes / sizeof(float);
                if (toReadSamples == 0) break;
                size_t readSamples = std::fread(floatBuffer.data(), sizeof(float), toReadSamples, f);
                if (readSamples == 0) break;
                if (boundedData) dataBytesRemaining -= static_cast<uint64_t>(readSamples) * sizeof(float);
                uint32_t readFrames = static_cast<uint32_t>(readSamples / channels);
                if (readFrames > 0 && !writer.write_frames(floatBuffer.data(), readFrames)) {
                    writeOk = false;
                    break;
                }
            }
        } else if (!isFloat && bitsPerSample == 16) {
            std::vector<int16_t> pcm16(samplesPerBatch);
            constexpr float kScale = 1.0f / 32768.0f;
            while (true) {
                size_t toReadBytes = next_read_bytes(samplesPerBatch * sizeof(int16_t));
                size_t toReadSamples = toReadBytes / sizeof(int16_t);
                if (toReadSamples == 0) break;
                size_t readSamples = std::fread(pcm16.data(), sizeof(int16_t), toReadSamples, f);
                if (readSamples == 0) break;
                if (boundedData) dataBytesRemaining -= static_cast<uint64_t>(readSamples) * sizeof(int16_t);
                for (size_t i = 0; i < readSamples; ++i) {
                    floatBuffer[i] = pcm16[i] * kScale;
                }
                uint32_t readFrames = static_cast<uint32_t>(readSamples / channels);
                if (readFrames > 0 && !writer.write_frames(floatBuffer.data(), readFrames)) {
                    writeOk = false;
                    break;
                }
            }
        } else if (!isFloat && bitsPerSample == 24) {
            // Bug (f): Support packed 24-bit little-endian signed PCM
            std::vector<uint8_t> raw(samplesPerBatch * 3);
            constexpr float kScale24 = 1.0f / 8388608.0f;
            while (true) {
                size_t toReadBytes = next_read_bytes(samplesPerBatch * 3);
                toReadBytes -= (toReadBytes % 3);
                if (toReadBytes == 0) break;
                size_t readBytes = std::fread(raw.data(), 1, toReadBytes, f);
                if (readBytes == 0) break;
                if (boundedData) dataBytesRemaining -= static_cast<uint64_t>(readBytes);
                size_t readSamples = readBytes / 3;
                for (size_t i = 0; i < readSamples; ++i) {
                    int32_t val = static_cast<int32_t>(raw[i * 3])
                                | (static_cast<int32_t>(raw[i * 3 + 1]) << 8)
                                | (static_cast<int32_t>(raw[i * 3 + 2]) << 16);
                    if (val & 0x800000) val |= 0xFF000000; // sign-extend to 32 bits
                    floatBuffer[i] = std::clamp(val * kScale24, -1.0f, 1.0f);
                }
                uint32_t readFrames = static_cast<uint32_t>(readSamples / channels);
                if (readFrames > 0 && !writer.write_frames(floatBuffer.data(), readFrames)) {
                    writeOk = false;
                    break;
                }
            }
        } else if (!isFloat && bitsPerSample == 32) {
            // Bug (f): Support 32-bit integer PCM
            std::vector<int32_t> pcm32(samplesPerBatch);
            constexpr float kScale32 = 1.0f / 2147483648.0f;
            while (true) {
                size_t toReadBytes = next_read_bytes(samplesPerBatch * sizeof(int32_t));
                size_t toReadSamples = toReadBytes / sizeof(int32_t);
                if (toReadSamples == 0) break;
                size_t readSamples = std::fread(pcm32.data(), sizeof(int32_t), toReadSamples, f);
                if (readSamples == 0) break;
                if (boundedData) dataBytesRemaining -= static_cast<uint64_t>(readSamples) * sizeof(int32_t);
                for (size_t i = 0; i < readSamples; ++i) {
                    floatBuffer[i] = std::clamp(pcm32[i] * kScale32, -1.0f, 1.0f);
                }
                uint32_t readFrames = static_cast<uint32_t>(readSamples / channels);
                if (readFrames > 0 && !writer.write_frames(floatBuffer.data(), readFrames)) {
                    writeOk = false;
                    break;
                }
            }
        } else {
            // Bug (f): Unsupported format - fail loudly instead of silently writing empty file
            writer.close();
            std::fclose(f);
            std::wcerr << L"[MfAudioWriter] Unsupported WAV format (audioFormat=" << audioFormat
                       << L", bitsPerSample=" << bitsPerSample << L")\n";
            return false;
        }

        if (std::ferror(f)) {
            std::wcerr << L"[MfAudioWriter] Read error during WAV conversion: " << wavPath << L"\n";
            writeOk = false;
        }

        std::fclose(f);
        bool finalizeOk = writer.finalize_and_close();
        if (!writeOk) {
            std::wcerr << L"[MfAudioWriter] Write error during WAV conversion: " << outCompressedPath << L"\n";
            return false;
        }
        return finalizeOk;
    }

    bool is_open() const noexcept { return isOpen_; }
    uint64_t total_frames() const noexcept { return totalFramesWritten_; }
    const std::wstring& file_path() const noexcept { return filePath_; }

private:
    bool isOpen_{false};
    bool mfStarted_{false};
    std::wstring filePath_;
    NativeContainerFormat format_{NativeContainerFormat::MP3};
    uint32_t sampleRate_{48000};
    uint32_t encoderSampleRate_{48000};
    uint32_t channels_{2};
    uint32_t bitrateKbps_{192};
    uint64_t totalFramesWritten_{0};
    DWORD streamIndex_{0};

    WavWriter wavWriter_;
    ComPtr<IMFSinkWriter> sinkWriter_;
    AudioResampler resampler_{48000, 48000, 2};
    std::vector<float> resampleBuffer_;
    std::vector<int16_t> pcmBuffer_;
};

} // namespace herorecorder
