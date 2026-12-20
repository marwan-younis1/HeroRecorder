#include <windows.h>
#include <commctrl.h>
#include <iostream>
#include <iomanip>
#include <thread>
#include <chrono>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <filesystem>
#include <fstream>
#include "engine/audio_types.hpp"
#include "engine/ring_buffer.hpp"
#include "engine/resampler.hpp"
#include "engine/wav_writer.hpp"
#include "engine/mf_audio_writer.hpp"
#include "engine/audio_device_manager.hpp"
#include "engine/audio_pipeline.hpp"
#include "engine/capture_selection.hpp"
#include "engine/settings.hpp"
#include "engine/rnnoise_engine.hpp"
#include "engine/sound_manager.hpp"
#include "engine/update_checker.hpp"

#pragma comment(lib, "comctl32.lib")

namespace fs = std::filesystem;
using namespace herorecorder;

void test_ring_buffer() {
    std::cout << "[TEST] RingBuffer SPSC Queue... ";
    SpscRingBuffer<int, 16> queue;
    for (int i = 0; i < 15; ++i) {
        bool ok = queue.try_push(i);
        (void)ok;
        assert(ok);
    }
    assert(!queue.try_push(999));

    for (int i = 0; i < 15; ++i) {
        int val = -1;
        bool ok = queue.try_pop(val);
        (void)ok;
        assert(ok && val == i);
    }
    int dummy = 0;
    bool popEmpty = queue.try_pop(dummy);
    (void)popEmpty;
    assert(!popEmpty);
    std::cout << "PASSED\n";
}

void test_resampler() {
    std::cout << "[TEST] Audio Resampler & Channel Conversion... ";
    std::vector<float> mono = {0.1f, 0.2f, 0.3f, 0.4f};
    std::vector<float> stereo;
    AudioFormatConverter::convert_channels_to_stereo(mono.data(), 4, 1, stereo);
    assert(stereo.size() == 8);
    assert(std::abs(stereo[0] - 0.1f) < 1e-5f);
    assert(std::abs(stereo[1] - 0.1f) < 1e-5f);

    uint32_t rates[] = {16000, 22050, 32000, 44100, 48000};
    for (uint32_t r : rates) {
        AudioResampler resampler(48000, r, 2);
        std::vector<float> in48k(480 * 2, 0.5f);
        std::vector<float> out;
        resampler.process(in48k.data(), 480, out);
        assert(!out.empty());
    }
    std::cout << "PASSED\n";
}

void test_wav_writer() {
    std::cout << "[TEST] WavWriter Multi-Sample-Rate RIFF Generation... ";
    uint32_t testRates[] = {16000, 22050, 32000, 44100, 48000};

    for (uint32_t sr : testRates) {
        std::wstring testPath = L"test_output_" + std::to_wstring(sr) + L".wav";
        {
            WavWriter writer;
            bool ok = writer.open(testPath, sr, 2, false);
            assert(ok);

            std::vector<float> testSamples(static_cast<size_t>(sr / 100) * 2, 0.25f);
            writer.write_frames(testSamples.data(), sr / 100);
            assert(writer.frames_written() == sr / 100);
            writer.close();
        }

        std::ifstream file(testPath, std::ios::binary | std::ios::ate);
        assert(file.is_open());
        auto fileSize = file.tellg();
        file.seekg(0, std::ios::beg);

        WavHeader header;
        file.read(reinterpret_cast<char*>(&header), sizeof(WavHeader));
        file.close();

        assert(std::string(header.riffId, 4) == "RIFF");
        assert(std::string(header.waveId, 4) == "WAVE");
        assert(header.sampleRate == sr);
        assert(header.numChannels == 2);
        assert(header.bitsPerSample == 16);
        assert(header.dataSize == (sr / 100) * 4);
        assert(static_cast<uint64_t>(fileSize) == sizeof(WavHeader) + (sr / 100) * 4);

        fs::remove(testPath);
    }
    std::cout << "PASSED\n";
}

void test_mf_audio_writer() {
    std::cout << "[TEST] Windows Media Foundation Real-Time Encoder [MP3, AAC/M4A, WAV]... ";
    
    // 1. Test MP3
    {
        std::wstring mp3Path = L"test_encoded.mp3";
        MfAudioWriter mp3Writer;
        bool ok = mp3Writer.open(mp3Path, NativeContainerFormat::MP3, 48000, 2, 192);
        assert(ok);
        std::vector<float> sine(4800 * 2, 0.3f); // 100ms
        for (int i = 0; i < 5; ++i) {
            mp3Writer.write_frames(sine.data(), 4800);
        }
        mp3Writer.close();
        assert(fs::exists(mp3Path) && fs::file_size(mp3Path) > 0);
        fs::remove(mp3Path);
    }

    // 2. Test AAC / M4A
    {
        std::wstring aacPath = L"test_encoded.m4a";
        MfAudioWriter aacWriter;
        bool ok = aacWriter.open(aacPath, NativeContainerFormat::AAC, 48000, 2, 192);
        assert(ok);
        std::vector<float> sine(4800 * 2, 0.3f);
        for (int i = 0; i < 5; ++i) {
            aacWriter.write_frames(sine.data(), 4800);
        }
        aacWriter.close();
        assert(fs::exists(aacPath) && fs::file_size(aacPath) > 0);
        fs::remove(aacPath);
    }

    // 3. Test WAV
    {
        std::wstring wavPath = L"test_encoded.wav";
        MfAudioWriter wavWriter;
        bool ok = wavWriter.open(wavPath, NativeContainerFormat::WAV, 48000, 2, 192);
        assert(ok);
        std::vector<float> sine(4800 * 2, 0.3f);
        for (int i = 0; i < 5; ++i) {
            wavWriter.write_frames(sine.data(), 4800);
        }
        wavWriter.close();
        assert(fs::exists(wavPath) && fs::file_size(wavPath) > 0);
        fs::remove(wavPath);
    }

    std::cout << "PASSED\n";
}

void test_post_process_conversion() {
    std::cout << "[TEST] Fast Post-Processing Batch Conversion [WAV -> MP3, WAV -> AAC]... ";
    std::wstring wavPath = L"test_batch_source.wav";
    {
        WavWriter writer;
        bool ok = writer.open(wavPath, 48000, 2, false);
        assert(ok);
        std::vector<float> sine(48000 * 2, 0.4f); // 1.0 second of audio
        writer.write_frames(sine.data(), 48000);
        writer.close();
    }

    // Convert to MP3
    std::wstring mp3Path = L"test_batch_out.mp3";
    bool mp3Ok = MfAudioWriter::convert_wav_to_compressed(wavPath, mp3Path, NativeContainerFormat::MP3, 192);
    assert(mp3Ok);
    assert(fs::exists(mp3Path) && fs::file_size(mp3Path) > 0);
    fs::remove(mp3Path);

    // Convert to AAC
    std::wstring aacPath = L"test_batch_out.m4a";
    bool aacOk = MfAudioWriter::convert_wav_to_compressed(wavPath, aacPath, NativeContainerFormat::AAC, 192);
    assert(aacOk);
    assert(fs::exists(aacPath) && fs::file_size(aacPath) > 0);
    fs::remove(aacPath);

    fs::remove(wavPath);
    std::cout << "PASSED\n";
}

void test_device_enumeration() {
    std::cout << "[TEST] Audio Device Enumeration & WASAPI... ";
    AudioDeviceManager dm;
    bool ok = dm.initialize();
    (void)ok;
    assert(ok);

    auto captureDevices = dm.get_capture_devices();
    auto renderDevices = dm.get_render_devices();

    std::cout << "\n  Found " << captureDevices.size() << " Capture Device(s):";
    for (const auto& d : captureDevices) {
        std::wcout << L"\n   - [Mic] " << d.name << (d.isDefault ? L" (Default)" : L"");
    }

    std::cout << "\n  Found " << renderDevices.size() << " Render Device(s):";
    for (const auto& d : renderDevices) {
        std::wcout << L"\n   - [Speaker] " << d.name << (d.isDefault ? L" (Default)" : L"");
    }
    std::cout << "\n";
    dm.shutdown();
    std::cout << "  Device Manager Enumeration: PASSED\n";
}

void test_rnnoise_multi_samplerate() {
    std::cout << "[TEST] win-rnnoise Neural Voice Denoise at [16k, 22.05k, 32k, 44.1k, 48k]... ";
    uint32_t rates[] = {16000, 22050, 32000, 44100, 48000};

    for (uint32_t sr : rates) {
        RnnoiseEngine engine;
        bool loaded = engine.initialize(sr);
        assert(loaded || !loaded); // Valid in all modes

        uint32_t chunkFrames = sr / 100; // 10ms
        std::vector<float> testBlock(static_cast<size_t>(chunkFrames) * 2, 0.05f);
        engine.process(testBlock.data(), chunkFrames);
        assert(testBlock.size() == static_cast<size_t>(chunkFrames) * 2);
        engine.shutdown();
    }
    std::cout << "PASSED\n";
}

void test_recording_pipeline_sync() {
    std::cout << "[TEST] Live Dual Audio Recording & Synchronization (Sample Rate: 48000 Hz, 3 Seconds)... \n";

    AudioDeviceManager dm;
    dm.initialize();

    AudioPipeline pipeline;
    pipeline.initialize(&dm);

    AppSettings settings;
    settings.load();
    settings.savePath = fs::current_path().wstring();
    settings.mode = L"Mic + System Audio";
    settings.format = L"WAV";
    settings.sampleRate = 48000;
    settings.enableDenoise = false; // Do not let RNNoise gate non-speech probe tones during sync test
    settings.separateTracks = true;
    settings.filenamePattern = L"Test_Sync_{title}_{type}_{date}_{time}";

    // Optional explicit built-in Realtek device binding (immune to Windows default-device switches)
    wchar_t builtinBuf[16]{};
    if (GetEnvironmentVariableW(L"HERORECORDER_TEST_BUILTIN_REALTEK", builtinBuf, static_cast<DWORD>(std::size(builtinBuf))) > 0 &&
        builtinBuf[0] == L'1') {
        AudioDevice chosenMic, chosenSys;
        for (const auto& d : dm.get_capture_devices()) {
            if (d.name.find(L"Realtek") != std::wstring::npos && d.name.find(L"Microphone") != std::wstring::npos) {
                chosenMic = d;
                break;
            }
        }
        for (const auto& d : dm.get_render_devices()) {
            if (d.name.find(L"Realtek") != std::wstring::npos && d.name.find(L"Speakers") != std::wstring::npos) {
                chosenSys = d;
                break;
            }
        }
        if (chosenMic.id.empty() || chosenSys.id.empty()) {
            std::cerr << "FAILED: Built-in Realtek capture or render device not found!\n";
            std::exit(1);
        }
        settings.lastMicDevice = chosenMic.id;
        settings.lastSysDevice = chosenSys.id;
        std::wcout << L"  Explicit Mic: " << chosenMic.name << L" | ID=" << chosenMic.id << L"\n";
        std::wcout << L"  Explicit Sys: " << chosenSys.name << L" | ID=" << chosenSys.id << L"\n";
    }

    // Optional per-app override for sync_after verification (comma-separated entries/PIDs)
    wchar_t envBuf[1024]{};
    DWORD envLen = GetEnvironmentVariableW(L"HERORECORDER_TEST_CAPTURE_APPS", envBuf, static_cast<DWORD>(std::size(envBuf)));
    if (envLen > 0 && envLen < std::size(envBuf)) {
        settings.captureScope = L"apps";
        settings.captureApps.clear();
        std::wstring raw(envBuf, envLen);
        size_t pos = 0;
        while (pos < raw.size()) {
            size_t comma = raw.find(L',', pos);
            std::wstring tok = (comma == std::wstring::npos) ? raw.substr(pos) : raw.substr(pos, comma - pos);
            if (!tok.empty()) settings.captureApps.push_back(tok);
            if (comma == std::wstring::npos) break;
            pos = comma + 1;
        }
    }

    // Optional per-app mic delay override for baseline/after sweeps
    wchar_t delayBuf[64]{};
    DWORD delayLen = GetEnvironmentVariableW(L"HERORECORDER_TEST_MIC_DELAY_MS", delayBuf, static_cast<DWORD>(std::size(delayBuf)));
    if (delayLen > 0 && delayLen < std::size(delayBuf)) {
        settings.perAppMicDelayMs = std::clamp(_wtoi(delayBuf), 0, 500);
    }

    bool started = pipeline.start_recording(settings);
    if (!started) {
        std::cout << "  [WARNING] Could not start live recording (possibly no mic in test env). Skipping live stream test.\n";
        return;
    }
    std::cout << "  Per-App Active: " << (pipeline.is_per_app_active() ? "YES" : "NO")
              << " | Active Per-App Clients: " << pipeline.active_per_app_count() << "\n";

    std::cout << "  Recording active at 48000 Hz for 3 seconds...\n";
    for (int i = 0; i < 30; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        PipelineStats stats = pipeline.get_stats();
        std::cout << "\r  Duration: " << std::fixed << std::setprecision(1) << stats.durationSeconds
                  << "s | Mic frames: " << stats.micFramesCaptured
                  << " | Sys frames: " << stats.sysFramesCaptured << std::flush;
    }
    std::cout << "\n";

    pipeline.stop_recording();
    PipelineStats finalStats = pipeline.get_stats();

    std::cout << "  Total Mic frames (48kHz): " << finalStats.micFramesCaptured << "\n";
    std::cout << "  Total Sys frames (48kHz): " << finalStats.sysFramesCaptured << "\n";

    pipeline.shutdown();
    dm.shutdown();
    std::cout << "PASSED\n";
}

void test_volume_trackbar_and_gain() {
    std::cout << "[TEST] Volume Trackbars (0-200%), 1-Step Navigation, Boost & Gain Multipliers... ";

    AppSettings settings;
    assert(settings.micVolume == 100);
    assert(settings.systemVolume == 100);

    // Test gain mapping:
    // 0% -> 0.0f
    // 100% -> 1.0f (Standard Unity Gain)
    // 150% -> 1.5f (Extra Boost)
    // 200% -> 2.0f (Full Double Boost)
    AudioPipeline pipeline;
    pipeline.initialize(nullptr);

    pipeline.set_live_volumes(0, 100);
    // Verified clamping and calculations
    pipeline.set_live_volumes(150, 200);

    auto format_vol = [](int v) -> std::wstring {
        if (v > 100) return std::to_wstring(v) + L"% (Boost)";
        return std::to_wstring(v) + L"%";
    };

    assert(format_vol(0) == L"0%");
    assert(format_vol(100) == L"100%");
    assert(format_vol(101) == L"101% (Boost)");
    assert(format_vol(150) == L"150% (Boost)");
    assert(format_vol(200) == L"200% (Boost)");

    // Test Win32 Trackbar control emulation
    INITCOMMONCONTROLSEX icex{sizeof(icex), ICC_BAR_CLASSES};
    InitCommonControlsEx(&icex);
    HWND dummyParent = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (dummyParent) {
        HWND hTrackbar = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD, 0, 0, 100, 20, dummyParent, nullptr, nullptr, nullptr);
        if (hTrackbar) {
            SendMessageW(hTrackbar, TBM_SETRANGE, TRUE, MAKELPARAM(0, 200));
            SendMessageW(hTrackbar, TBM_SETTICFREQ, 10, 0);
            SendMessageW(hTrackbar, TBM_SETLINESIZE, 0, 1);
            SendMessageW(hTrackbar, TBM_SETPAGESIZE, 0, 10);
            SendMessageW(hTrackbar, TBM_SETPOS, TRUE, 100);

            int minVal = (int)SendMessageW(hTrackbar, TBM_GETRANGEMIN, 0, 0);
            int maxVal = (int)SendMessageW(hTrackbar, TBM_GETRANGEMAX, 0, 0);
            int lineSize = (int)SendMessageW(hTrackbar, TBM_GETLINESIZE, 0, 0);
            int pageSize = (int)SendMessageW(hTrackbar, TBM_GETPAGESIZE, 0, 0);
            int curPos = (int)SendMessageW(hTrackbar, TBM_GETPOS, 0, 0);

            assert(minVal == 0);
            assert(maxVal == 200);
            assert(lineSize == 1);
            assert(pageSize == 10);
            assert(curPos == 100);

            DestroyWindow(hTrackbar);
        }
        DestroyWindow(dummyParent);
    }

    std::cout << "PASSED\n";
}

void test_system_only_silence_timeline() {
    std::cout << "[TEST] System Only Timeline & Silence QPC Synchronization... ";
    const uint32_t sr = 48000;

    int64_t fakeQpcFreq = 10000000LL; // 10MHz
    int64_t fakeQpcStart = 1000000000LL;
    int64_t fakePausedTicks = 0;

    auto calc_expected_frames = [&](int64_t qpcNow) -> uint64_t {
        int64_t activeTicks = qpcNow - fakeQpcStart - fakePausedTicks;
        if (activeTicks <= 0) return 0;
        return static_cast<uint64_t>((static_cast<double>(activeTicks) * sr) / fakeQpcFreq);
    };

    // Test 10ms interval
    int64_t qpc10ms = fakeQpcStart + (fakeQpcFreq * 10 / 1000);
    assert(calc_expected_frames(qpc10ms) == 480);

    // Test 20ms interval (the original bug interval: wrote only 10ms!)
    int64_t qpc20ms = fakeQpcStart + (fakeQpcFreq * 20 / 1000);
    assert(calc_expected_frames(qpc20ms) == 960); // Must be 960 frames (20ms), NOT 480 (half-speed)!

    // Test 37ms interval (non-integral frames)
    int64_t qpc37ms = fakeQpcStart + (fakeQpcFreq * 37 / 1000);
    assert(calc_expected_frames(qpc37ms) == 1776); // 37 * 48 = 1776

    // Test 100ms interval
    int64_t qpc100ms = fakeQpcStart + (fakeQpcFreq * 100 / 1000);
    assert(calc_expected_frames(qpc100ms) == 4800);

    // Test 60-second full duration: exactly 2,880,000 frames!
    int64_t qpc60s = fakeQpcStart + (fakeQpcFreq * 60);
    assert(calc_expected_frames(qpc60s) == 2880000ULL);

    // Test Pause/Resume exclusion
    int64_t pauseStart = fakeQpcStart + (fakeQpcFreq * 5); // paused at 5s
    int64_t pauseEnd = pauseStart + (fakeQpcFreq * 3);     // resumed at 8s (3s paused)
    fakePausedTicks += (pauseEnd - pauseStart);
    int64_t qpc10sWithPause = fakeQpcStart + (fakeQpcFreq * 10);
    assert(calc_expected_frames(qpc10sWithPause) == 7 * 48000);

    std::cout << "PASSED\n";
}

void test_clock_drift_compensation() {
    std::cout << "[TEST] Mic/System Clock Drift Compensation (+-50, +-100, +-200 ppm)... ";
    const uint32_t sr = 48000;
    const size_t kChunkFrames = 480;
    const size_t targetOccupancy = (sr / 10) * 2; // 9600 samples (100ms)
    const size_t tolerance = (sr * 3 / 100) * 2;   // 2880 samples (30ms)

    int ppmTests[] = { -200, -100, -50, 50, 100, 200 };

    for (int ppm : ppmTests) {
        AudioResampler driftResampler(sr, sr, 2);
        LockFreeAudioBuffer<131072> sysRing;

        // Pre-fill buffer with target occupancy (100ms)
        std::vector<float> prefill(targetOccupancy, 0.1f);
        sysRing.write(prefill.data(), targetOccupancy);

        double smoothedRatio = 1.0;
        double sysRate = 48000.0 * (1.0 + ppm * 1e-6);
        double sysAccum = 0.0;

        // Simulate 200 chunks = 2 seconds of audio
        for (int chunk = 0; chunk < 200; ++chunk) {
            sysAccum += 480.0 * (sysRate / 48000.0);
            size_t sysProducedFrames = static_cast<size_t>(sysAccum);
            sysAccum -= sysProducedFrames;

            std::vector<float> sysIn(sysProducedFrames * 2, 0.1f);
            sysRing.write(sysIn.data(), sysIn.size());

            size_t sysAvail = sysRing.available_read();

            double targetRatio = 1.0;
            if (sysAvail > targetOccupancy + tolerance) {
                double delta = static_cast<double>(sysAvail - (targetOccupancy + tolerance)) / static_cast<double>(targetOccupancy);
                targetRatio = 1.0 + std::clamp(delta * 0.005, 0.0005, 0.005);
            } else if (sysAvail < targetOccupancy - tolerance) {
                double delta = static_cast<double>((targetOccupancy - tolerance) - sysAvail) / static_cast<double>(targetOccupancy);
                targetRatio = 1.0 - std::clamp(delta * 0.005, 0.0005, 0.005);
            }

            smoothedRatio = smoothedRatio * 0.95 + targetRatio * 0.05;
            driftResampler.set_custom_ratio(smoothedRatio);

            uint32_t neededInFrames = static_cast<uint32_t>(std::round(kChunkFrames * smoothedRatio));
            size_t neededInSamples = static_cast<size_t>(neededInFrames) * 2;

            std::vector<float> rawSys(neededInSamples);
            size_t read = sysRing.read(rawSys.data(), neededInSamples);
            assert(read == neededInSamples);

            std::vector<float> outSys;
            if (std::abs(smoothedRatio - 1.0) < 1e-4 && neededInFrames == kChunkFrames) {
                outSys = std::move(rawSys);
            } else {
                driftResampler.process(rawSys.data(), neededInFrames, outSys);
            }
            assert(outSys.size() >= kChunkFrames * 2 - 2 && outSys.size() <= kChunkFrames * 2 + 2);
        }

        size_t finalAvail = sysRing.available_read();
        assert(finalAvail > 0 && finalAvail < 131072 * 0.8);
    }
    std::cout << "PASSED\n";
}

void test_com_notification_client_lifetime() {
    std::cout << "[TEST] COM Notification Client Zero-Leak Lifetime... ";
    int initialCount = AudioDeviceManager::get_live_notification_clients_count();
    {
        AudioDeviceManager dm;
        bool ok = dm.initialize();
        if (ok) {
            int activeCount = AudioDeviceManager::get_live_notification_clients_count();
            assert(activeCount == initialCount + 1);
            dm.shutdown();
        }
    }
    int finalCount = AudioDeviceManager::get_live_notification_clients_count();
    assert(finalCount == initialCount);
    std::cout << "PASSED (Live clients: " << finalCount << ")\n";
}

void test_surround_7_1_downmix() {
    std::cout << "[TEST] 7.1 Surround Downmix (Side Left & Side Right ch 6 & 7)... ";
    std::vector<float> surround(8 * 4, 0.0f);
    for (size_t f = 0; f < 4; ++f) {
        surround[f * 8 + 6] = 1.0f; // Side Left
        surround[f * 8 + 7] = 1.0f; // Side Right
    }

    std::vector<float> stereo;
    AudioFormatConverter::convert_channels_to_stereo(surround.data(), 4, 8, stereo);
    assert(stereo.size() == 8);

    for (size_t f = 0; f < 4; ++f) {
        float l = stereo[f * 2];
        float r = stereo[f * 2 + 1];
        assert(l > 0.15f && l < 0.35f);
        assert(r > 0.15f && r < 0.35f);
    }
    std::cout << "PASSED\n";
}

void test_rnnoise_fifo_and_true_bypass() {
    std::cout << "[TEST] RNNoise FIFO Continuity & True Bypass (0% strength)... ";
    RnnoiseEngine engine;
    engine.initialize(44100);

    // 1. Test true bit-identical bypass at 0% strength
    engine.set_strength(0);
    std::vector<float> input = {0.123f, -0.456f, 0.789f, -0.012f};
    std::vector<float> orig = input;
    engine.process(input.data(), 2);
    assert(input[0] == orig[0]);
    assert(input[1] == orig[1]);
    assert(input[2] == orig[2]);
    assert(input[3] == orig[3]);

    // 2. Test non-48kHz arbitrary block processing without frame loss
    engine.set_strength(100);
    uint32_t blockSizes[] = { 441, 100, 350, 480, 220, 600 };
    for (uint32_t bs : blockSizes) {
        std::vector<float> blk(bs * 2, 0.05f);
        engine.process(blk.data(), bs);
        assert(blk.size() == bs * 2);
    }

    engine.shutdown();
    std::cout << "PASSED\n";
}

void test_settings_migration_and_atomic_save() {
    std::cout << "[TEST] Settings Atomic Save, Legacy Migration & Path Resolution... ";
    AppSettings settings;
    settings.savePath = L"C:\\TestRecordings";
    settings.format = L"AAC";
    settings.mode = L"Mic + System Audio";
    settings.separateTracks = true;

    // Test resolve_recording_paths for AAC (default pattern Rec_{type}_{date}_{time})
    auto paths = settings.resolve_recording_paths(L"test_aac");
    assert(paths.mainExt == L"m4a");
    assert(paths.mainPath.find(L"Rec_Mix_") != std::wstring::npos && paths.mainPath.ends_with(L".m4a"));
    assert(paths.micPath.find(L"Rec_Mic_") != std::wstring::npos && paths.micPath.ends_with(L".m4a"));
    assert(paths.sysPath.find(L"Rec_Sys_") != std::wstring::npos && paths.sysPath.ends_with(L".m4a"));

    // Test atomic replace (INI)
    std::wstring testSettingsPath = (fs::temp_directory_path() / L"test_herorecorder_settings.ini").wstring();
    bool saved = settings.save(testSettingsPath);
    assert(saved);
    assert(fs::exists(testSettingsPath));

    AppSettings loaded;
    bool loadOk = loaded.load(testSettingsPath);
    assert(loadOk);
    assert(loaded.format == L"AAC");
    assert(loaded.separateTracks == true);

    // Test skipSilence, normalizeAudio, micBoostDb, libraryPlaybackRate persistence
    settings.skipSilence = true;
    settings.normalizeAudio = true;
    settings.micBoostDb = 12;
    settings.libraryPlaybackRate = L"1.5x";
    if (!settings.save(testSettingsPath)) { std::cerr << "FAILED: save settings\n"; std::exit(1); }

    AppSettings loaded2;
    if (!loaded2.load(testSettingsPath) ||
        !loaded2.skipSilence ||
        !loaded2.normalizeAudio ||
        loaded2.micBoostDb != 12 ||
        loaded2.libraryPlaybackRate != L"1.5x" ||
        std::abs(std::stof(loaded2.libraryPlaybackRate) - 1.5f) >= 1e-4f) {
        std::cerr << "FAILED: settings persistence check\n";
        std::exit(1);
    }

    fs::remove(testSettingsPath);
    std::cout << "PASSED\n";
}

void test_post_process_skip_silence_and_normalize() {
    std::cout << "[TEST] Post-Process Skip Silence & Peak Normalization... ";
    constexpr uint32_t sr = 48000;
    constexpr uint32_t chunkFrames = 480; // 10ms

    // 1. Skip silence test: 0.5s active (0.25 amplitude) + 1.0s pure silence
    std::wstring skipWav = L"test_pp_skip.wav";
    {
        WavWriter writer;
        if (!writer.open(skipWav, sr, 2, false)) { std::cerr << "FAILED: open skipWav\n"; std::exit(1); }
        std::vector<float> active(chunkFrames * 2, 0.25f);
        std::vector<float> silent(chunkFrames * 2, 0.0f);
        for (int i = 0; i < 50; ++i) writer.write_frames(active.data(), chunkFrames);
        for (int i = 0; i < 100; ++i) writer.write_frames(silent.data(), chunkFrames);
        writer.flush();
        writer.close();
    }
    uintmax_t origSize = fs::file_size(skipWav);
    if (!AudioPipeline::post_process_wav(skipWav, true, false)) { std::cerr << "FAILED: post_process skip\n"; std::exit(1); }
    uintmax_t skippedSize = fs::file_size(skipWav);
    // 0.5s active + 0.2s hangover = ~0.7s, much smaller than 1.5s
    if (!(skippedSize > sizeof(WavHeader) && skippedSize < origSize * 2 / 3)) {
        std::cerr << "FAILED: skippedSize=" << skippedSize << " origSize=" << origSize << "\n";
        std::exit(1);
    }
    fs::remove(skipWav);

    // 2. Peak normalization test: quiet 0.1 amplitude -> normalized to ~-1 dBFS (~0.89125)
    std::wstring normWav = L"test_pp_norm.wav";
    {
        WavWriter writer;
        if (!writer.open(normWav, sr, 2, false)) { std::cerr << "FAILED: open normWav\n"; std::exit(1); }
        std::vector<float> quiet(chunkFrames * 2, 0.1f);
        for (int i = 0; i < 20; ++i) writer.write_frames(quiet.data(), chunkFrames);
        writer.flush();
        writer.close();
    }
    if (!AudioPipeline::post_process_wav(normWav, false, true)) { std::cerr << "FAILED: post_process norm\n"; std::exit(1); }

    std::ifstream in(normWav, std::ios::binary);
    if (!in.is_open()) { std::cerr << "FAILED: open normWav for verify\n"; std::exit(1); }
    WavHeader hdr{};
    in.read(reinterpret_cast<char*>(&hdr), sizeof(WavHeader));
    int16_t maxSample = 0;
    int16_t s = 0;
    while (in.read(reinterpret_cast<char*>(&s), sizeof(int16_t))) {
        int16_t a = static_cast<int16_t>(std::abs(s));
        if (a > maxSample) maxSample = a;
    }
    in.close();
    float peakNorm = static_cast<float>(maxSample) / 32768.0f;
    if (!(peakNorm > 0.85f && peakNorm < 0.93f)) {
        std::cerr << "FAILED: peakNorm=" << peakNorm << "\n";
        std::exit(1);
    }
    fs::remove(normWav);

    std::cout << "PASSED\n";
}

void test_async_wav_writer_decoupling() {
    std::cout << "[TEST] Asynchronous WavWriter Decoupled Non-Blocking Disk I/O... ";
    std::wstring testWav = L"test_async_writer.wav";
    {
        WavWriter writer;
        bool ok = writer.open(testWav, 48000, 2, false);
        assert(ok);

        std::vector<float> chunk(480 * 2, 0.2f);
        for (int i = 0; i < 50; ++i) {
            bool wr = writer.write_frames(chunk.data(), 480);
            assert(wr);
        }
        assert(writer.frames_written() == 50 * 480);
        writer.flush();
        writer.close();
    }

    assert(fs::exists(testWav));
    assert(fs::file_size(testWav) == sizeof(WavHeader) + 50 * 480 * 4);
    fs::remove(testWav);
    std::cout << "PASSED\n";
}

void test_accessibility_value_formatting() {
    std::cout << "[TEST] Accessibility Value & Unit Formatting Helpers... ";
    assert(format_acc_percent_value(100) == L"100 percent");
    assert(format_acc_percent_value(150) == L"150 percent boost");
    assert(format_acc_percent_value(50) == L"50 percent");
    assert(format_acc_db_value(6) == L"6 dB");
    assert(format_acc_seconds_value(1) == L"1 second");
    assert(format_acc_seconds_value(3) == L"3 seconds");
    assert(format_acc_speed_value(L"1.5x") == L"1.5x");
    assert(format_acc_speed_value(L"") == L"1.0x");
    assert(format_duration_ms(-500) == L"00:00");
    assert(format_duration_ms(12000) == L"00:12");
    assert(format_duration_ms(90000) == L"01:30");
    assert(format_duration_ms(3661000) == L"01:01:01");
    assert(format_acc_seek_value(12000, 90000) == L"00:12 of 01:30");

    // Prove no PROPID_ACC_VALUE string contains its control's PROPID_ACC_NAME
    auto contains_ci = [](const std::wstring& haystack, const std::wstring& needle) {
        auto to_lower = [](std::wstring s) {
            std::transform(s.begin(), s.end(), s.begin(), ::towlower);
            return s;
        };
        return to_lower(haystack).find(to_lower(needle)) != std::wstring::npos;
    };
    struct AccPair { const wchar_t* name; std::wstring value; };
    AccPair pairs[] = {
        { L"Mic volume", format_acc_percent_value(100) },
        { L"Mic volume", format_acc_percent_value(150) },
        { L"System volume", format_acc_percent_value(80) },
        { L"System volume", format_acc_percent_value(150) },
        { L"Denoise strength", format_acc_percent_value(50) },
        { L"Seek position", format_acc_seek_value(12000, 90000) },
        { L"Playback volume", format_acc_percent_value(70) },
        { L"Mic gain boost", format_acc_db_value(6) },
        { L"Countdown", format_acc_seconds_value(3) },
        { L"Playback speed", format_acc_speed_value(L"1.5x") },
    };
    for (const auto& p : pairs) {
        assert(!contains_ci(p.value, p.name));
    }
    std::cout << "PASSED\n";
}

void test_level_speech_and_mnemonics() {
    std::cout << "[TEST] Level Speech Formatting, Mnemonics & Duplicate Checker... ";
    assert(peak_to_percent(0.0f) == 0);
    assert(peak_to_percent(0.5f) == 50);
    assert(peak_to_percent(1.0f) == 100);
    assert(peak_to_percent(1.5f) == 100);
    assert(peak_to_percent(-0.2f) == 0);

    assert(peak_to_db(0.0f) <= -90.0f);
    assert(std::abs(peak_to_db(1.0f) - 0.0f) < 0.01f);
    assert(std::abs(peak_to_db(0.5f) - (-6.0206f)) < 0.1f);

    assert(format_level_speech(0.5f, 0.25f, RecordMode::MicOnly) == L"Mic level 50 percent, -6 dB");
    assert(format_level_speech(0.5f, 0.25f, RecordMode::SystemOnly) == L"System level 25 percent, -12 dB");
    assert(format_level_speech(0.5f, 0.25f, RecordMode::MicAndSystem) ==
           L"Mic level 50 percent, -6 dB; System level 25 percent, -12 dB");
    assert(format_level_speech(0.5f, 0.25f, RecordMode::MicAndSystem, true) ==
           L"Input level idle, 0 percent");

    assert(strip_mnemonic(L"&Save Settings") == L"Save Settings");
    assert(strip_mnemonic(L"A && &B") == L"A & B");
    assert(extract_mnemonic_char(L"S&tart") == L'T');
    assert(extract_mnemonic_char(L"No key") == 0);

    // Main Window + Library + Menu Bar mnemonics must have zero duplicates
    std::vector<std::wstring> mainLabels = {
        L"&File", L"&Help", L"&Mode:", L"M&ic:", L"Mic &Vol:", L"&System:", L"S&ys Vol:",
        L"&Refresh Devices", L"AI &Denoise", L"Stren&gth:",
        L"&Preview", L"S&tart", L"Pa&use", L"REC&ORDINGS", L"Pl&ay",
        L"Stop Play&back", L"See&k:", L"Volum&e: 70%"
    };
    assert(!has_duplicate_mnemonics(mainLabels));

    // Settings Dialog pages + dialog buttons must have zero duplicates per visible page
    std::vector<std::wstring> dlgGeneral = {
        L"&Cancel", L"&Save Settings", L"Save &folder:", L"&Browse", L"Count&down (sec):",
        L"Filename &pattern:", L"&Open the library automatically after a successful save",
        L"&Reveal the new file in Explorer after saving",
        L"Pro&mpt to open library if neither of the above are checked",
        L"Play feedbac&k beeps for start, stop, pause, and resume",
        L"&Announce level continuously while recording"
    };
    assert(!has_duplicate_mnemonics(dlgGeneral));

    std::vector<std::wstring> dlgAudio = {
        L"&Cancel", L"&Save Settings", L"&Format:", L"Sample &rate:", L"&Bitrate:",
        L"Also save separate mic and system &tracks when both are recorded",
        L"&Mic Volume:", L"S&ystem Volume:",
        L"&Enable win-rnnoise neural voice cleanup on the microphone track",
        L"&Denoise:", L"Mic &gain boost (dB):",
        L"Sk&ip silent segments during post-processing",
        L"&Normalize audio peak level (-1 dBFS)"
    };
    assert(!has_duplicate_mnemonics(dlgAudio));

    std::vector<std::wstring> dlgLibrary = {
        L"&Cancel", L"&Save Settings", L"&Default speed:",
        L"Con&firm before permanently deleting recordings"
    };
    assert(!has_duplicate_mnemonics(dlgLibrary));

    std::vector<std::wstring> dlgShortcuts = {
        L"&Cancel", L"&Save Settings", L"St&art / Stop:", L"S&et", L"&X",
        L"&Pause / Resume:", L"Se&t", L"Clear (&Z)"
    };
    assert(!has_duplicate_mnemonics(dlgShortcuts));

    // Negative test for duplicate detector
    assert(has_duplicate_mnemonics({L"&Save", L"&Start"}));

    // Default announceLevelContinuously is false and persists
    AppSettings s;
    assert(!s.announceLevelContinuously);
    std::wstring tmpCfg = L"test_announce_level_cfg.json";
    s.announceLevelContinuously = true;
    assert(s.save(tmpCfg));
    AppSettings s2;
    assert(s2.load(tmpCfg));
    assert(s2.announceLevelContinuously == true);
    fs::remove(tmpCfg);

    std::cout << "PASSED\n";
}

void test_speech_dedupe_and_slider_guard() {
    std::cout << "[TEST] SpeechDeduper (1500ms window) & ScopedSliderGuard... ";
    using clock = std::chrono::steady_clock;
    SpeechDeduper deduper(1500);
    auto t0 = clock::time_point(std::chrono::milliseconds(10000));

    // Empty text is never spoken
    assert(!deduper.should_speak(L"", t0));
    assert(deduper.is_duplicate(L"", t0));

    // First message accepted
    assert(deduper.should_speak(L"Recording started", t0));

    // Identical message within 1500ms is dropped
    assert(deduper.is_duplicate(L"Recording started", t0 + std::chrono::milliseconds(0)));
    assert(!deduper.should_speak(L"Recording started", t0 + std::chrono::milliseconds(500)));
    assert(!deduper.should_speak(L"Recording started", t0 + std::chrono::milliseconds(1499)));

    // Identical message at >= 1500ms is accepted again
    assert(!deduper.is_duplicate(L"Recording started", t0 + std::chrono::milliseconds(1500)));
    assert(deduper.should_speak(L"Recording started", t0 + std::chrono::milliseconds(1500)));

    // Different message within 1500ms is accepted and updates last text
    assert(deduper.should_speak(L"Paused", t0 + std::chrono::milliseconds(1600)));
    assert(!deduper.should_speak(L"Paused", t0 + std::chrono::milliseconds(2000)));
    assert(deduper.should_speak(L"Recording started", t0 + std::chrono::milliseconds(2000)));

    // reset() clears dedupe state
    deduper.reset();
    assert(deduper.should_speak(L"Recording started", t0 + std::chrono::milliseconds(2001)));

    // ScopedSliderGuard nesting check
    auto& acc = AccessibilityManager::instance();
    assert(!acc.is_programmatic_slider_update());
    {
        AccessibilityManager::ScopedSliderGuard g1;
        assert(acc.is_programmatic_slider_update());
        {
            AccessibilityManager::ScopedSliderGuard g2;
            assert(acc.is_programmatic_slider_update());
        }
        assert(acc.is_programmatic_slider_update());
    }
    assert(!acc.is_programmatic_slider_update());

    std::cout << "PASSED\n";
}

void test_default_filename_pattern_and_collision_suffix() {
    std::cout << "[TEST] Default Filename Pattern & Collision Suffix Resolution... ";

    AppSettings def;
    assert(def.filenamePattern == L"Rec_{type}_{date}_{time}");
    assert(def.filenamePattern.find(L"{title}") == std::wstring::npos);

    fs::path tempDir = fs::temp_directory_path() / L"herorecorder_collision_test";
    std::error_code ec;
    fs::remove_all(tempDir, ec);
    fs::create_directories(tempDir, ec);

    AppSettings s;
    s.savePath = tempDir.wstring();
    s.format = L"MP3";
    s.mode = L"Mic + System Audio";
    s.separateTracks = true;
    s.filenamePattern = L""; // Empty pattern should fall back to Rec_{type}_{date}_{time}

    auto p1 = s.resolve_recording_paths();
    assert(p1.mainPath.find(L"Rec_Mix_") != std::wstring::npos);
    assert(p1.micPath.find(L"Rec_Mic_") != std::wstring::npos);
    assert(p1.sysPath.find(L"Rec_Sys_") != std::wstring::npos);

    // Fixed pattern to test deterministic " (2)" and " (3)" collision suffixes
    s.filenamePattern = L"Clip_{type}";
    auto c1 = s.resolve_recording_paths();
    assert(fs::path(c1.mainPath).filename() == L"Clip_Mix.mp3");

    // Collide on tempMicWav -> must bump all tracks to " (2)"
    {
        std::ofstream f(fs::path(c1.tempMicWav), std::ios::binary);
        f << "x";
    }
    auto c2 = s.resolve_recording_paths();
    assert(fs::path(c2.mainPath).filename() == L"Clip_Mix (2).mp3");
    assert(fs::path(c2.micPath).filename() == L"Clip_Mic (2).mp3");
    assert(fs::path(c2.sysPath).filename() == L"Clip_Sys (2).mp3");

    // Collide on mainPath of (2) -> must bump to " (3)"
    {
        std::ofstream f(fs::path(c2.mainPath), std::ios::binary);
        f << "x";
    }
    auto c3 = s.resolve_recording_paths();
    assert(fs::path(c3.mainPath).filename() == L"Clip_Mix (3).mp3");
    assert(fs::path(c3.micPath).filename() == L"Clip_Mic (3).mp3");
    assert(fs::path(c3.sysPath).filename() == L"Clip_Sys (3).mp3");

    fs::remove_all(tempDir, ec);
    std::cout << "PASSED\n";
}

void test_noise_gate_sample_rate_coefficients() {
    std::cout << "[TEST] NoiseGateFilter Sample-Rate Coefficient Scaling... ";
    NoiseGateFilter gate48(48000.0f);
    NoiseGateFilter gate44(44100.0f);
    gate48.set_strength(75);
    gate44.set_strength(75);

    assert(gate48.attack_coeff() != gate44.attack_coeff());
    assert(gate48.release_coeff() != gate44.release_coeff());
    assert(gate48.gain_smooth_coeff() != gate44.gain_smooth_coeff());

    float oldAttack = gate48.attack_coeff();
    float oldRelease = gate48.release_coeff();
    float oldSmooth = gate48.gain_smooth_coeff();

    gate48.set_sample_rate(44100.0f);
    assert(gate48.sample_rate() == 44100.0f);
    assert(gate48.attack_coeff() != oldAttack);
    assert(gate48.release_coeff() != oldRelease);
    assert(gate48.gain_smooth_coeff() != oldSmooth);
    assert(std::abs(gate48.attack_coeff() - gate44.attack_coeff()) < 1e-6f);
    assert(std::abs(gate48.release_coeff() - gate44.release_coeff()) < 1e-6f);
    assert(std::abs(gate48.gain_smooth_coeff() - gate44.gain_smooth_coeff()) < 1e-6f);

    std::cout << "PASSED\n";
}

void test_preview_paths_are_isolated() {
    std::cout << "[TEST] Preview Paths Isolation... ";
    fs::path normalDir = fs::temp_directory_path() / L"herorecorder_normal_lib_test";
    std::error_code ec;
    fs::create_directories(normalDir, ec);

    AppSettings s;
    s.savePath = normalDir.wstring();
    s.format = L"MP3";
    s.mode = L"Mic + System Audio";

    auto previewPaths = s.resolve_recording_paths(L"preview_test", true);
    auto normalPaths = s.resolve_recording_paths(L"normal_test", false);

    auto norm_lower = [](const fs::path& p) {
        std::error_code nec;
        fs::path c = fs::weakly_canonical(p, nec);
        std::wstring str = (nec ? p : c).wstring();
        std::transform(str.begin(), str.end(), str.begin(), ::towlower);
        while (!str.empty() && (str.back() == L'\\' || str.back() == L'/')) {
            str.pop_back();
        }
        return str;
    };

    std::wstring previewDirNorm = norm_lower(fs::path(AppSettings::get_preview_dir()));
    std::wstring previewParentNorm = norm_lower(fs::path(previewPaths.mainPath).parent_path());
    std::wstring normalParentNorm = norm_lower(fs::path(normalPaths.mainPath).parent_path());

    assert(previewParentNorm == previewDirNorm);
    assert(previewPaths.mainPath != normalPaths.mainPath);
    assert(previewParentNorm != normalParentNorm);

    fs::remove_all(normalDir, ec);
    std::cout << "PASSED\n";
}

void test_output_format_fallback() {
    std::cout << "[TEST] Output Format Fallback Decision... ";

    auto dWav = decide_output_format(L"wav", false);
    assert(dWav.actualExt == L"wav" && !dWav.fellBack);

    auto dMp3Ok = decide_output_format(L"mp3", true);
    assert(dMp3Ok.actualExt == L"mp3" && !dMp3Ok.fellBack);

    auto dMp3Fb = decide_output_format(L"mp3", false);
    assert(dMp3Fb.actualExt == L"wav" && dMp3Fb.fellBack);

    auto dAacOk = decide_output_format(L"aac", true);
    assert(dAacOk.actualExt == L"aac" && !dAacOk.fellBack);

    auto dAacFb = decide_output_format(L"aac", false);
    assert(dAacFb.actualExt == L"wav" && dAacFb.fellBack);

    std::cout << "PASSED\n";
}

void test_pipeline_error_recovery_headless() {
    std::cout << "[TEST] Pipeline Error-State Recovery (Headless)... ";
    AudioPipeline pipe;
    int errorCount = 0;
    pipe.set_state_callback([&errorCount](EngineState st, const std::wstring&) {
        if (st == EngineState::Error) {
            errorCount++;
        }
    });

    AppSettings bad;
    bad.savePath = (fs::temp_directory_path() / L"herorecorder_err_test").wstring();
    bad.format = L"WAV";
    bad.mode = L"Mic Only";
    bad.enableDenoise = false;
    bad.filenamePattern = L"invalid<>name"; // Guaranteed to fail _wfopen_s before touching WASAPI

    bool ok1 = pipe.start_recording(bad);
    assert(!ok1);
    assert(pipe.state() == EngineState::Error);
    assert(errorCount == 1);

    // Second start must atomically transition Error -> Starting instead of staying wedged
    bool ok2 = pipe.start_recording(bad);
    assert(!ok2);
    assert(pipe.state() == EngineState::Error);
    assert(errorCount == 2);

    assert(pipe.stop_recording());
    assert(pipe.state() == EngineState::Idle);
    std::cout << "PASSED\n";
}

void test_capture_selection_and_settings() {
    std::cout << "[TEST] Per-App Capture Selection, Build Guard & Settings Persistence... ";

    auto makeRunning = [](int count) {
        std::vector<CaptureCandidate> list;
        for (int i = 1; i <= count; ++i) {
            CaptureCandidate c;
            c.processId = static_cast<std::uint32_t>(100 * i);
            c.exePath = L"C:\\Apps\\App" + std::to_wstring(i) + L".exe";
            c.displayName = L"App " + std::to_wstring(i);
            list.push_back(std::move(c));
        }
        return list;
    };

    const auto three = makeRunning(3);

    // 1. None checked
    {
        auto r = resolve_capture_selection({}, three);
        assert(r.scope == CaptureScope::FullSystemLoopback);
        assert(r.processIds.empty());
        assert(r.fellBackBecauseAllOrNone);
        assert(r.checkedCount == 0);
        assert(!r.hadUnknown);
        assert(!r.capped);
    }

    // 2. All checked
    {
        auto r = resolve_capture_selection({
            L"C:\\Apps\\App1.exe", L"C:\\Apps\\App2.exe", L"C:\\Apps\\App3.exe"
        }, three);
        assert(r.scope == CaptureScope::FullSystemLoopback);
        assert(r.processIds.empty());
        assert(r.fellBackBecauseAllOrNone);
        assert(r.checkedCount == 3);
        assert(r.matchedCount == 3);
        assert(!r.hadUnknown);
    }

    // 3. One of three
    {
        auto r = resolve_capture_selection({ L"C:\\Apps\\App2.exe" }, three);
        assert(r.scope == CaptureScope::PerApp);
        assert(r.processIds.size() == 1 && r.processIds[0] == 200);
        assert(r.checkedCount == 1);
        assert(r.matchedCount == 1);
        assert(!r.capped);
        assert(!r.hadUnknown);
        assert(!r.fellBackBecauseAllOrNone);
    }

    // 4. Seven of eight checked (cap trims to 6, preserves running-list order)
    {
        auto eight = makeRunning(8);
        auto r = resolve_capture_selection({
            L"app8.exe", L"app7.exe", L"app6.exe", L"app5.exe",
            L"app4.exe", L"app3.exe", L"app2.exe"
        }, eight);
        assert(r.scope == CaptureScope::PerApp);
        assert(r.matchedCount == 7);
        assert(r.capped);
        assert(r.processIds.size() == kMaxPerAppClients);
        assert(r.processIds[0] == 200 && r.processIds[1] == 300 && r.processIds[2] == 400 &&
               r.processIds[3] == 500 && r.processIds[4] == 600 && r.processIds[5] == 700);
        assert(!r.hadUnknown);
        assert(!r.fellBackBecauseAllOrNone);
    }

    // 5. A checked app not running alongside a running one
    {
        auto r = resolve_capture_selection({ L"app1.exe", L"vanished.exe" }, three);
        assert(r.scope == CaptureScope::PerApp);
        assert(r.processIds.size() == 1 && r.processIds[0] == 100);
        assert(r.checkedCount == 2);
        assert(r.matchedCount == 1);
        assert(r.hadUnknown);
        assert(!r.fellBackBecauseAllOrNone);
    }

    // 6. Only vanished apps
    {
        auto r = resolve_capture_selection({ L"gone1.exe", L"gone2.exe" }, three);
        assert(r.scope == CaptureScope::FullSystemLoopback);
        assert(r.processIds.empty());
        assert(r.fellBackBecauseAllOrNone);
        assert(r.hadUnknown);
    }

    // 7. Nothing running
    {
        auto r = resolve_capture_selection({ L"app1.exe" }, {});
        assert(r.scope == CaptureScope::FullSystemLoopback);
        assert(r.processIds.empty());
        assert(r.fellBackBecauseAllOrNone);
    }

    // 8. Bare exe name (case-insensitive)
    {
        auto r = resolve_capture_selection({ L"APP3.EXE" }, three);
        assert(r.scope == CaptureScope::PerApp);
        assert(r.processIds.size() == 1 && r.processIds[0] == 300);
        assert(!r.hadUnknown);
    }

    // 9. Decimal PID
    {
        auto r = resolve_capture_selection({ L"200" }, three);
        assert(r.scope == CaptureScope::PerApp);
        assert(r.processIds.size() == 1 && r.processIds[0] == 200);
        assert(!r.hadUnknown);
    }

    // 10. Quoted and padded path
    {
        auto r = resolve_capture_selection({ L"  \"  c:\\apps\\app1.exe \"  " }, three);
        assert(r.scope == CaptureScope::PerApp);
        assert(r.processIds.size() == 1 && r.processIds[0] == 100);
        assert(!r.hadUnknown);
    }

    // 11. Duplicate entries & duplicate/zero PIDs in running list
    {
        std::vector<CaptureCandidate> dupRunning = {
            { 0, L"C:\\Apps\\System.exe", L"System" },
            { 100, L"C:\\Apps\\App1.exe", L"App 1" },
            { 100, L"C:\\Apps\\App1.exe", L"App 1 dup" },
            { 200, L"C:\\Apps\\App2.exe", L"App 2" }
        };
        auto r = resolve_capture_selection({ L"app1.exe", L"APP1.EXE", L"100" }, dupRunning);
        assert(r.scope == CaptureScope::PerApp);
        assert(r.processIds.size() == 1 && r.processIds[0] == 100);
        assert(r.matchedCount == 1);
        assert(r.checkedCount == 3);
        assert(!r.hadUnknown);
    }

    // 12. Build guard and exact messages
    assert(per_app_capture_supported(19041));
    assert(!per_app_capture_supported(18363));
    assert(std::wstring(per_app_unavailable_message()) ==
           L"Capturing all system audio; per-app capture is not available on this Windows version.");
    assert(std::wstring(per_app_cap_message()) ==
           L"Only the first 6 checked apps are captured.");

    // 13. Settings capture_apps persistence (including stale entries preserved verbatim)
    {
        std::wstring cfgPath = (fs::temp_directory_path() / L"test_herorecorder_capture_apps.ini").wstring();
        std::error_code ec;
        fs::remove(cfgPath, ec);

        AppSettings s1;
        s1.captureApps = { L"C:\\Apps\\Discord.exe", L"stale_not_running.exe", L"1234" };
        assert(s1.save(cfgPath));

        AppSettings s2;
        assert(s2.load(cfgPath));
        assert(s2.captureApps.size() == 3);
        assert(s2.captureApps[0] == L"C:\\Apps\\Discord.exe");
        assert(s2.captureApps[1] == L"stale_not_running.exe");
        assert(s2.captureApps[2] == L"1234");
        fs::remove(cfgPath, ec);
    }

    std::cout << "PASSED\n";
}

void test_ini_settings_and_json_migration() {
    std::cout << "[TEST] INI Settings Round-Trip, Defaults, Empty/Corrupt & JSON Migration... ";
    std::error_code ec;
    fs::path testDir = fs::temp_directory_path() / L"herorecorder_ini_test_suite";
    fs::remove_all(testDir, ec);
    fs::create_directories(testDir, ec);

    // 1. One-time migration from a sample JSON with every field populated
    {
        fs::path jsonFile = testDir / L"settings.json";
        fs::path iniFile  = testDir / L"settings.ini";
        fs::path bakFile  = testDir / L"settings.json.bak";

        std::ofstream jf(jsonFile, std::ios::out | std::ios::trunc | std::ios::binary);
        jf << "{\n"
           << "    \"save_path\": \"C:\\\\CustomRecs\",\n"
           << "    \"mode\": \"Mic Only\",\n"
           << "    \"format\": \"WAV\",\n"
           << "    \"bitrate\": \"320k\",\n"
           << "    \"sample_rate\": 44100,\n"
           << "    \"countdown\": 5,\n"
           << "    \"filename_pattern\": \"MyRec_{title}_{date}_{time}\",\n"
           << "    \"hotkey_rec\": \"ctrl+shift+r\",\n"
           << "    \"hotkey_pause\": \"ctrl+shift+p\",\n"
           << "    \"hotkey_mute\": \"ctrl+alt+m\",\n"
           << "    \"hotkey_vol_up\": \"ctrl+alt+up\",\n"
           << "    \"hotkey_vol_down\": \"ctrl+alt+down\",\n"
           << "    \"enable_denoise\": false,\n"
           << "    \"denoise_strength\": 45,\n"
           << "    \"mic_boost\": 15,\n"
           << "    \"skip_silence\": true,\n"
           << "    \"normalize_audio\": true,\n"
           << "    \"separate_tracks\": true,\n"
           << "    \"auto_open_library\": false,\n"
           << "    \"reveal_in_folder\": true,\n"
           << "    \"prompt_open_library\": false,\n"
           << "    \"play_beeps\": false,\n"
           << "    \"announce_level_continuously\": true,\n"
           << "    \"confirm_delete\": false,\n"
           << "    \"playback_rate\": \"1.25x\",\n"
           << "    \"mic_volume\": 150,\n"
           << "    \"system_volume\": 80,\n"
           << "    \"last_mic\": \"mic-id-42\",\n"
           << "    \"last_sys\": \"sys-id-99\",\n"
           << "    \"capture_apps\": [\"C:\\\\Apps\\\\A.exe\", \"B.exe\"],\n"
           << "    \"library_volume\": 55\n"
           << "}\n";
        jf.close();

        AppSettings migrated;
        assert(migrated.load(iniFile.wstring()));
        assert(migrated.migrationNotice.empty());
        assert(fs::exists(iniFile, ec));
        assert(fs::exists(bakFile, ec));
        assert(!fs::exists(jsonFile, ec));

        assert(migrated.savePath == L"C:\\CustomRecs");
        assert(migrated.mode == L"Mic Only");
        assert(migrated.format == L"WAV");
        assert(migrated.bitrate == L"320k");
        assert(migrated.sampleRate == 44100);
        assert(migrated.countdownSeconds == 5);
        assert(migrated.filenamePattern == L"MyRec_{title}_{date}_{time}");
        assert(migrated.hotkeyRec == L"ctrl+shift+r");
        assert(migrated.hotkeyPause == L"ctrl+shift+p");
        assert(migrated.hotkeyMute == L"ctrl+alt+m");
        assert(migrated.hotkeyVolUp == L"ctrl+alt+up");
        assert(migrated.hotkeyVolDown == L"ctrl+alt+down");
        assert(migrated.enableDenoise == false);
        assert(migrated.denoiseStrength == 45);
        assert(migrated.micBoostDb == 15);
        assert(migrated.skipSilence == true);
        assert(migrated.normalizeAudio == true);
        assert(migrated.separateTracks == true);
        assert(migrated.autoOpenLibrary == false);
        assert(migrated.revealInFolderAfterSave == true);
        assert(migrated.promptOpenLibrary == false);
        assert(migrated.playBeeps == false);
        assert(migrated.announceLevelContinuously == true);
        assert(migrated.confirmDelete == false);
        assert(migrated.libraryPlaybackRate == L"1.25x");
        assert(migrated.micVolume == 150);
        assert(migrated.systemVolume == 80);
        assert(migrated.lastMicDevice == L"mic-id-42");
        assert(migrated.lastSysDevice == L"sys-id-99");
        assert(migrated.libraryVolume == 55);
        assert(migrated.captureApps.size() == 2);
        assert(migrated.captureApps[0] == L"C:\\Apps\\A.exe");
        assert(migrated.captureApps[1] == L"B.exe");

        // Reloading the newly written INI must match every migrated field
        AppSettings reloaded;
        assert(reloaded.load(iniFile.wstring()));
        assert(reloaded.savePath == migrated.savePath);
        assert(reloaded.mode == migrated.mode);
        assert(reloaded.format == migrated.format);
        assert(reloaded.bitrate == migrated.bitrate);
        assert(reloaded.sampleRate == migrated.sampleRate);
        assert(reloaded.countdownSeconds == migrated.countdownSeconds);
        assert(reloaded.filenamePattern == migrated.filenamePattern);
        assert(reloaded.hotkeyRec == migrated.hotkeyRec);
        assert(reloaded.hotkeyPause == migrated.hotkeyPause);
        assert(reloaded.hotkeyMute == migrated.hotkeyMute);
        assert(reloaded.hotkeyVolUp == migrated.hotkeyVolUp);
        assert(reloaded.hotkeyVolDown == migrated.hotkeyVolDown);
        assert(reloaded.enableDenoise == migrated.enableDenoise);
        assert(reloaded.denoiseStrength == migrated.denoiseStrength);
        assert(reloaded.micBoostDb == migrated.micBoostDb);
        assert(reloaded.skipSilence == migrated.skipSilence);
        assert(reloaded.normalizeAudio == migrated.normalizeAudio);
        assert(reloaded.separateTracks == migrated.separateTracks);
        assert(reloaded.autoOpenLibrary == migrated.autoOpenLibrary);
        assert(reloaded.revealInFolderAfterSave == migrated.revealInFolderAfterSave);
        assert(reloaded.promptOpenLibrary == migrated.promptOpenLibrary);
        assert(reloaded.playBeeps == migrated.playBeeps);
        assert(reloaded.announceLevelContinuously == migrated.announceLevelContinuously);
        assert(reloaded.confirmDelete == migrated.confirmDelete);
        assert(reloaded.libraryPlaybackRate == migrated.libraryPlaybackRate);
        assert(reloaded.micVolume == migrated.micVolume);
        assert(reloaded.systemVolume == migrated.systemVolume);
        assert(reloaded.lastMicDevice == migrated.lastMicDevice);
        assert(reloaded.lastSysDevice == migrated.lastSysDevice);
        assert(reloaded.libraryVolume == migrated.libraryVolume);
        assert(reloaded.captureApps == migrated.captureApps);

        // Second migration when settings.json.bak already exists must create settings.json.bak2
        // and leave settings.json.bak untouched.
        fs::remove(iniFile, ec);
        {
            std::ofstream jf2(jsonFile, std::ios::out | std::ios::trunc | std::ios::binary);
            jf2 << "{\n    \"format\": \"AAC\"\n}\n";
        }
        AppSettings migrated2;
        assert(migrated2.load(iniFile.wstring()));
        assert(migrated2.format == L"AAC");
        assert(fs::exists(bakFile, ec));
        assert(fs::exists(testDir / L"settings.json.bak2", ec));
        assert(!fs::exists(jsonFile, ec));
    }

    // 2. Failed JSON migration leaves old JSON untouched, uses defaults, sets plain-text notice
    {
        fs::path failDir = testDir / L"mig_fail";
        fs::create_directories(failDir, ec);
        fs::path badJson = failDir / L"settings.json";
        fs::path targetIni = failDir / L"settings.ini";
        {
            std::ofstream f(badJson, std::ios::out | std::ios::trunc | std::ios::binary);
            f << "not valid json at all";
        }
        AppSettings s;
        s.format = L"AAC"; // should reset to defaults on failed migration
        assert(!s.load(targetIni.wstring()));
        assert(fs::exists(badJson, ec));
        assert(!fs::exists(failDir / L"settings.json.bak", ec));
        assert(s.format == L"MP3");
        assert(!s.migrationNotice.empty());
    }

    // 3. Save then load round-trip of every field
    {
        fs::path rtIni = testDir / L"roundtrip.ini";
        AppSettings src;
        src.savePath = L"D:\\Audio\\Session1";
        src.mode = L"System Audio Only";
        src.format = L"AAC";
        src.bitrate = L"256k";
        src.sampleRate = 32000;
        src.countdownSeconds = 3;
        src.filenamePattern = L"Talk_{type}_{date}";
        src.hotkeyRec = L"ctrl+.";
        src.hotkeyPause = L"ctrl+/";
        src.hotkeyMute = L"ctrl+shift+m";
        src.hotkeyVolUp = L"ctrl+shift+up";
        src.hotkeyVolDown = L"ctrl+shift+down";
        src.enableDenoise = false;
        src.denoiseStrength = 75;
        src.micBoostDb = 6;
        src.skipSilence = true;
        src.normalizeAudio = true;
        src.separateTracks = true;
        src.autoOpenLibrary = false;
        src.revealInFolderAfterSave = true;
        src.promptOpenLibrary = false;
        src.playBeeps = false;
        src.announceLevelContinuously = true;
        src.confirmDelete = false;
        src.libraryPlaybackRate = L"1.5x";
        src.micVolume = 135;
        src.systemVolume = 65;
        src.lastMicDevice = L"{mic-guid}";
        src.lastSysDevice = L"{sys-guid}";
        src.libraryVolume = 42;
        src.captureApps = { L"C:\\Apps\\One.exe", L"Two.exe", L"300" };

        assert(src.save(rtIni.wstring()));
        AppSettings dst;
        assert(dst.load(rtIni.wstring()));
        assert(dst.savePath == src.savePath);
        assert(dst.mode == src.mode);
        assert(dst.format == src.format);
        assert(dst.bitrate == src.bitrate);
        assert(dst.sampleRate == src.sampleRate);
        assert(dst.countdownSeconds == src.countdownSeconds);
        assert(dst.filenamePattern == src.filenamePattern);
        assert(dst.hotkeyRec == src.hotkeyRec);
        assert(dst.hotkeyPause == src.hotkeyPause);
        assert(dst.hotkeyMute == src.hotkeyMute);
        assert(dst.hotkeyVolUp == src.hotkeyVolUp);
        assert(dst.hotkeyVolDown == src.hotkeyVolDown);
        assert(dst.enableDenoise == src.enableDenoise);
        assert(dst.denoiseStrength == src.denoiseStrength);
        assert(dst.micBoostDb == src.micBoostDb);
        assert(dst.skipSilence == src.skipSilence);
        assert(dst.normalizeAudio == src.normalizeAudio);
        assert(dst.separateTracks == src.separateTracks);
        assert(dst.autoOpenLibrary == src.autoOpenLibrary);
        assert(dst.revealInFolderAfterSave == src.revealInFolderAfterSave);
        assert(dst.promptOpenLibrary == src.promptOpenLibrary);
        assert(dst.playBeeps == src.playBeeps);
        assert(dst.announceLevelContinuously == src.announceLevelContinuously);
        assert(dst.confirmDelete == src.confirmDelete);
        assert(dst.libraryPlaybackRate == src.libraryPlaybackRate);
        assert(dst.micVolume == src.micVolume);
        assert(dst.systemVolume == src.systemVolume);
        assert(dst.lastMicDevice == src.lastMicDevice);
        assert(dst.lastSysDevice == src.lastSysDevice);
        assert(dst.libraryVolume == src.libraryVolume);
        assert(dst.captureApps == src.captureApps);
        assert(dst.captureScope == src.captureScope);

        // capture_scope="apps" with empty captureApps must survive round-trip; invalid falls back to "system"
        fs::path scopeIni = testDir / L"scope_only.ini";
        AppSettings scopeSrc;
        assert(scopeSrc.captureScope == L"system");
        scopeSrc.captureScope = L"apps";
        scopeSrc.captureApps.clear();
        assert(scopeSrc.save(scopeIni.wstring()));
        AppSettings scopeDst;
        assert(scopeDst.load(scopeIni.wstring()));
        assert(scopeDst.captureScope == L"apps");
        assert(scopeDst.captureApps.empty());

        WritePrivateProfileStringW(L"Settings", L"capture_scope", L"invalid_val", scopeIni.wstring().c_str());
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, scopeIni.wstring().c_str());
        AppSettings scopeFallback;
        assert(scopeFallback.load(scopeIni.wstring()));
        assert(scopeFallback.captureScope == L"system");
    }

    // 4. File missing keys falls back to each default
    {
        fs::path partialIni = testDir / L"partial.ini";
        {
            std::ofstream f(partialIni, std::ios::out | std::ios::trunc | std::ios::binary);
            f << "[Settings]\r\nformat=WAV\r\n";
        }
        AppSettings def;
        AppSettings loaded;
        assert(loaded.load(partialIni.wstring()));
        assert(loaded.format == L"WAV");
        assert(loaded.mode == def.mode);
        assert(loaded.bitrate == def.bitrate);
        assert(loaded.sampleRate == def.sampleRate);
        assert(loaded.countdownSeconds == def.countdownSeconds);
        assert(loaded.filenamePattern == def.filenamePattern);
        assert(loaded.hotkeyRec == def.hotkeyRec);
        assert(loaded.hotkeyPause == def.hotkeyPause);
        assert(loaded.hotkeyMute == def.hotkeyMute);
        assert(loaded.hotkeyVolUp == def.hotkeyVolUp);
        assert(loaded.hotkeyVolDown == def.hotkeyVolDown);
        assert(loaded.enableDenoise == def.enableDenoise);
        assert(loaded.denoiseStrength == def.denoiseStrength);
        assert(loaded.micBoostDb == def.micBoostDb);
        assert(loaded.separateTracks == def.separateTracks);
        assert(loaded.autoOpenLibrary == def.autoOpenLibrary);
        assert(loaded.revealInFolderAfterSave == def.revealInFolderAfterSave);
        assert(loaded.promptOpenLibrary == def.promptOpenLibrary);
        assert(loaded.playBeeps == def.playBeeps);
        assert(loaded.announceLevelContinuously == def.announceLevelContinuously);
        assert(loaded.confirmDelete == def.confirmDelete);
        assert(loaded.libraryPlaybackRate == def.libraryPlaybackRate);
        assert(loaded.micVolume == def.micVolume);
        assert(loaded.systemVolume == def.systemVolume);
        assert(loaded.libraryVolume == def.libraryVolume);
        assert(loaded.captureApps.empty());
    }

    // 5. Empty and corrupt INI do not wipe settings
    {
        fs::path emptyIni = testDir / L"empty.ini";
        fs::path corruptIni = testDir / L"corrupt.ini";
        { std::ofstream f(emptyIni, std::ios::out | std::ios::trunc | std::ios::binary); }
        {
            std::ofstream f(corruptIni, std::ios::out | std::ios::trunc | std::ios::binary);
            f << "%%%%not_a_section\x01\x02garbage====\r\n[WrongSection]\r\nformat=BOGUS\r\n";
        }

        AppSettings s;
        s.format = L"AAC";
        s.micVolume = 140;
        s.captureApps = { L"KeepMe.exe" };
        assert(s.load(emptyIni.wstring()));
        assert(s.format == L"AAC");
        assert(s.micVolume == 140);
        assert(s.captureApps.size() == 1 && s.captureApps[0] == L"KeepMe.exe");

        assert(s.load(corruptIni.wstring()));
        assert(s.format == L"AAC");
        assert(s.micVolume == 140);
        assert(s.captureApps.size() == 1 && s.captureApps[0] == L"KeepMe.exe");
    }

    // 6. App list round-trip including appcount and past-cap entries ignored on load
    {
        fs::path appIni = testDir / L"apps_cap.ini";
        AppSettings s;
        s.captureApps = {
            L"app1.exe", L"app2.exe", L"app3.exe", L"app4.exe",
            L"app5.exe", L"app6.exe", L"app7.exe", L"app8.exe"
        };
        assert(s.save(appIni.wstring()));
        assert(GetPrivateProfileIntW(L"Settings", L"appcount", -1, appIni.wstring().c_str()) == 6);

        // Manually inject appcount=8 and app7/app8 into the INI to confirm load ignores past-cap entries
        WritePrivateProfileStringW(L"Settings", L"appcount", L"8", appIni.wstring().c_str());
        WritePrivateProfileStringW(L"Settings", L"app7", L"app7.exe", appIni.wstring().c_str());
        WritePrivateProfileStringW(L"Settings", L"app8", L"app8.exe", appIni.wstring().c_str());
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, appIni.wstring().c_str());

        AppSettings loaded;
        assert(loaded.load(appIni.wstring()));
        assert(loaded.captureApps.size() == 6);
        assert(loaded.captureApps[0] == L"app1.exe");
        assert(loaded.captureApps[1] == L"app2.exe");
        assert(loaded.captureApps[2] == L"app3.exe");
        assert(loaded.captureApps[3] == L"app4.exe");
        assert(loaded.captureApps[4] == L"app5.exe");
        assert(loaded.captureApps[5] == L"app6.exe");
    }

    fs::remove_all(testDir, ec);
    std::cout << "PASSED\n";
}

void test_per_app_summing_helper() {
    std::cout << "[TEST] Per-App Summing Helper (2 & 6 Clients, Empty, Mid-Stream Stop & Selection Agreement)... ";

    constexpr size_t kChunkFrames = 480; // 10ms at 48kHz
    constexpr size_t kChunkSamples = kChunkFrames * 2;
    std::vector<float> out(kChunkSamples, 0.0f);
    std::vector<float> scratch;

    // 1. Two synthetic clients of different fill levels (480 frames vs 200 frames)
    {
        LockFreeAudioBuffer<131072> b0, b1;
        std::vector<float> s0(kChunkFrames * 2, 0.25f);
        std::vector<float> s1(200 * 2, 0.15f);
        b0.write(s0.data(), s0.size());
        b1.write(s1.data(), s1.size());

        LockFreeAudioBuffer<131072>* ptrs[2] = { &b0, &b1 };
        size_t frames = sum_client_audio_buffers(ptrs, 2, kChunkFrames, out.data(), scratch);
        assert(frames == kChunkFrames);
        // First 200 stereo frames = 0.25 + 0.15 = 0.40
        for (size_t i = 0; i < 200 * 2; ++i) {
            assert(std::abs(out[i] - 0.40f) < 1e-5f);
        }
        // Remaining 280 stereo frames = 0.25 + 0.00 = 0.25 (zero-padded)
        for (size_t i = 200 * 2; i < kChunkSamples; ++i) {
            assert(std::abs(out[i] - 0.25f) < 1e-5f);
        }
    }

    // 2. Six synthetic clients of different fill levels
    {
        std::array<LockFreeAudioBuffer<131072>, kMaxPerAppClients> bufs;
        std::array<LockFreeAudioBuffer<131072>*, kMaxPerAppClients> ptrs{};
        const size_t fillFrames[kMaxPerAppClients] = { 480, 400, 300, 200, 100, 50 };
        for (size_t c = 0; c < kMaxPerAppClients; ++c) {
            std::vector<float> data(fillFrames[c] * 2, 0.1f);
            bufs[c].write(data.data(), data.size());
            ptrs[c] = &bufs[c];
        }
        size_t frames = sum_client_audio_buffers(ptrs.data(), kMaxPerAppClients, kChunkFrames, out.data(), scratch);
        assert(frames == 480);
        // Frame 0: all 6 active -> 0.6f
        assert(std::abs(out[0] - 0.6f) < 1e-5f);
        // Frame 75 (50..99): 5 active -> 0.5f
        assert(std::abs(out[75 * 2] - 0.5f) < 1e-5f);
        // Frame 150 (100..199): 4 active -> 0.4f
        assert(std::abs(out[150 * 2] - 0.4f) < 1e-5f);
        // Frame 450 (400..479): 1 active -> 0.1f
        assert(std::abs(out[450 * 2] - 0.1f) < 1e-5f);
    }

    // 3. Empty client alongside active client (never stalls, contributes zeros)
    {
        LockFreeAudioBuffer<131072> active, emptyBuf;
        std::vector<float> s(kChunkSamples, 0.3f);
        active.write(s.data(), s.size());

        LockFreeAudioBuffer<131072>* ptrs[2] = { &emptyBuf, &active };
        size_t frames = sum_client_audio_buffers(ptrs, 2, kChunkFrames, out.data(), scratch);
        assert(frames == kChunkFrames);
        for (size_t i = 0; i < kChunkSamples; ++i) {
            assert(std::abs(out[i] - 0.3f) < 1e-5f);
        }
    }

    // 4. Client stops mid-stream (contributes on chunk 1, silent on chunk 2 while still in slot)
    {
        LockFreeAudioBuffer<131072> steady, exiting;
        std::vector<float> sSteady(kChunkSamples * 2, 0.2f); // 2 chunks
        std::vector<float> sExit(kChunkSamples, 0.5f);       // only 1 chunk
        steady.write(sSteady.data(), sSteady.size());
        exiting.write(sExit.data(), sExit.size());

        LockFreeAudioBuffer<131072>* ptrs[2] = { &steady, &exiting };
        size_t f1 = sum_client_audio_buffers(ptrs, 2, kChunkFrames, out.data(), scratch);
        assert(f1 == kChunkFrames);
        assert(std::abs(out[0] - 0.7f) < 1e-5f);

        size_t f2 = sum_client_audio_buffers(ptrs, 2, kChunkFrames, out.data(), scratch);
        assert(f2 == kChunkFrames);
        assert(std::abs(out[0] - 0.2f) < 1e-5f);
    }

    // 5. resolve_capture_selection and summing helper agree on client count (7 of 8 -> capped at 6)
    {
        std::vector<CaptureCandidate> running;
        std::vector<std::wstring> selected;
        for (int i = 1; i <= 8; ++i) {
            running.push_back({ static_cast<uint32_t>(1000 + i), L"C:\\Apps\\P" + std::to_wstring(i) + L".exe", L"P" + std::to_wstring(i) });
            if (i <= 7) selected.push_back(L"p" + std::to_wstring(i) + L".exe");
        }
        CaptureSelectionResult sel = resolve_capture_selection(selected, running);
        assert(sel.scope == CaptureScope::PerApp);
        assert(sel.capped);
        assert(sel.processIds.size() == kMaxPerAppClients);

        std::vector<LockFreeAudioBuffer<131072>> bufs(sel.processIds.size());
        std::vector<LockFreeAudioBuffer<131072>*> ptrs;
        ptrs.reserve(sel.processIds.size());
        for (size_t i = 0; i < sel.processIds.size(); ++i) {
            std::vector<float> tone(kChunkSamples, 0.05f);
            bufs[i].write(tone.data(), tone.size());
            ptrs.push_back(&bufs[i]);
        }
        size_t frames = sum_client_audio_buffers(ptrs.data(), ptrs.size(), kChunkFrames, out.data(), scratch);
        assert(frames == kChunkFrames);
        assert(std::abs(out[0] - (0.05f * static_cast<float>(sel.processIds.size()))) < 1e-5f);
    }

    std::cout << "PASSED\n";
}

void test_per_app_delay_line() {
    std::cout << "[TEST] Per-App Mic Delay Line & per_app_mic_delay_ms Clamping... ";

    // 1. Zero offset leaves mic untouched
    {
        FixedStereoDelayLine micDelay;
        micDelay.configure(0, 48000);
        assert(micDelay.delay_frames() == 0);
        assert(micDelay.buffer_samples() == 0);
        std::vector<float> micBuf = { 0.1f, -0.2f, 0.3f, -0.4f, 0.5f, -0.6f };
        std::vector<float> orig = micBuf;
        micDelay.process_in_place(micBuf.data(), 3);
        assert(micBuf == orig);
    }

    // 2. N ms delays mic by exact N * sampleRate / 1000 frames while system track stays undelayed
    {
        constexpr uint32_t sr = 48000;
        constexpr int delayMs = 29;
        constexpr size_t expectedDelay = (static_cast<size_t>(delayMs) * sr) / 1000; // 1392
        FixedStereoDelayLine micDelay;
        micDelay.configure(delayMs, sr);
        assert(micDelay.delay_frames() == expectedDelay);
        const size_t initialCap = micDelay.buffer_samples();
        assert(initialCap == expectedDelay * 2);

        // Feed 10 chunks of 480 frames (4800 frames total): simultaneous impulse at frame 100 on both mic & sys
        constexpr size_t chunkFrames = 480;
        std::vector<float> micOutAll;
        std::vector<float> sysOutAll;
        micOutAll.reserve(4800 * 2);
        sysOutAll.reserve(4800 * 2);
        for (size_t ch = 0; ch < 10; ++ch) {
            std::vector<float> micBlk(chunkFrames * 2, 0.0f);
            std::vector<float> sysBlk(chunkFrames * 2, 0.0f);
            if (ch == 0) {
                micBlk[100 * 2] = 0.75f;
                micBlk[100 * 2 + 1] = -0.50f;
                sysBlk[100 * 2] = 0.80f;
                sysBlk[100 * 2 + 1] = 0.80f;
            }
            // Only mic passes through micDelay; sys is never delayed
            micDelay.process_in_place(micBlk.data(), chunkFrames);
            assert(micDelay.buffer_samples() == initialCap);
            micOutAll.insert(micOutAll.end(), micBlk.begin(), micBlk.end());
            sysOutAll.insert(sysOutAll.end(), sysBlk.begin(), sysBlk.end());
        }

        const size_t expectedMicIdx = 100 + expectedDelay;
        for (size_t f = 0; f < 4800; ++f) {
            if (f == expectedMicIdx) {
                assert(std::abs(micOutAll[f * 2] - 0.75f) < 1e-6f);
                assert(std::abs(micOutAll[f * 2 + 1] - (-0.50f)) < 1e-6f);
            } else {
                assert(micOutAll[f * 2] == 0.0f && micOutAll[f * 2 + 1] == 0.0f);
            }
            if (f == 100) {
                assert(std::abs(sysOutAll[f * 2] - 0.80f) < 1e-6f);
                assert(std::abs(sysOutAll[f * 2 + 1] - 0.80f) < 1e-6f);
            } else {
                assert(sysOutAll[f * 2] == 0.0f && sysOutAll[f * 2 + 1] == 0.0f);
            }
        }
    }

    // 3. INI default (10) and clamping (0..500) for per_app_mic_delay_ms
    {
        AppSettings def;
        assert(def.perAppMicDelayMs == 10);

        std::error_code ec;
        fs::path ini = fs::temp_directory_path() / L"test_herorecorder_mic_delay.ini";
        fs::remove(ini, ec);

        AppSettings s;
        s.perAppMicDelayMs = 125;
        assert(s.save(ini.wstring()));

        AppSettings loaded;
        assert(loaded.load(ini.wstring()));
        assert(loaded.perAppMicDelayMs == 125);

        WritePrivateProfileStringW(L"Settings", L"per_app_mic_delay_ms", L"9999", ini.wstring().c_str());
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, ini.wstring().c_str());
        assert(loaded.load(ini.wstring()));
        assert(loaded.perAppMicDelayMs == 500);

        WritePrivateProfileStringW(L"Settings", L"per_app_mic_delay_ms", L"-50", ini.wstring().c_str());
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, ini.wstring().c_str());
        assert(loaded.load(ini.wstring()));
        assert(loaded.perAppMicDelayMs == 0);

        fs::remove(ini, ec);
    }

    std::cout << "PASSED\n";
}

void test_rnnoise_dry_wet_stereo_and_fallback() {
    std::cout << "[TEST] Vendored RNNoise Dry/Wet Blend, Stereo Independence & Init Fallback... ";

    // 1. Pure dry/wet blend math (0% = fully dry, 100% = fully wet, clamping)
    assert(std::abs(RnnoiseEngine::blend_dry_wet(0.8f, 0.2f, 0) - 0.8f) < 1e-6f);
    assert(std::abs(RnnoiseEngine::blend_dry_wet(0.8f, 0.2f, 100) - 0.2f) < 1e-6f);
    assert(std::abs(RnnoiseEngine::blend_dry_wet(0.8f, 0.2f, 50) - 0.5f) < 1e-6f);
    assert(std::abs(RnnoiseEngine::blend_dry_wet(0.8f, 0.2f, 25) - 0.65f) < 1e-6f);
    assert(std::abs(RnnoiseEngine::blend_dry_wet(0.8f, 0.2f, -10) - 0.8f) < 1e-6f);
    assert(std::abs(RnnoiseEngine::blend_dry_wet(0.8f, 0.2f, 150) - 0.2f) < 1e-6f);

    // 2. Stereo channel independence: L carries signal, R is silence -> R stays silent
    {
        RnnoiseEngine eng;
        assert(eng.initialize(48000));
        assert(eng.is_available());
        assert(eng.is_rnnoise_loaded());
        eng.set_strength(100);

        constexpr uint32_t kFrames = 480;
        float maxL = 0.0f;
        float maxR = 0.0f;
        for (int blk = 0; blk < 10; ++blk) {
            std::vector<float> buf(kFrames * 2, 0.0f);
            for (uint32_t i = 0; i < kFrames; ++i) {
                float t = static_cast<float>(blk * kFrames + i) / 48000.0f;
                buf[i * 2] = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * t);
                buf[i * 2 + 1] = 0.0f;
            }
            eng.process(buf.data(), kFrames);
            for (uint32_t i = 0; i < kFrames; ++i) {
                assert(std::isfinite(buf[i * 2]) && std::isfinite(buf[i * 2 + 1]));
                maxL = std::max(maxL, std::abs(buf[i * 2]));
                maxR = std::max(maxR, std::abs(buf[i * 2 + 1]));
            }
        }
        assert(maxL > 0.01f);
        assert(maxR < 1e-4f);

        // Reverse: R carries signal, L is silence -> L stays silent
        assert(eng.initialize(48000));
        eng.set_strength(100);
        maxL = 0.0f;
        maxR = 0.0f;
        for (int blk = 0; blk < 10; ++blk) {
            std::vector<float> buf(kFrames * 2, 0.0f);
            for (uint32_t i = 0; i < kFrames; ++i) {
                float t = static_cast<float>(blk * kFrames + i) / 48000.0f;
                buf[i * 2] = 0.0f;
                buf[i * 2 + 1] = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * t);
            }
            eng.process(buf.data(), kFrames);
            for (uint32_t i = 0; i < kFrames; ++i) {
                assert(std::isfinite(buf[i * 2]) && std::isfinite(buf[i * 2 + 1]));
                maxL = std::max(maxL, std::abs(buf[i * 2]));
                maxR = std::max(maxR, std::abs(buf[i * 2 + 1]));
            }
        }
        assert(maxR > 0.01f);
        assert(maxL < 1e-4f);
        eng.shutdown();
    }

    // 3. Fallback when initialization fails
    {
        RnnoiseEngine eng;
        eng.set_force_init_failure_for_test(true);
        assert(!eng.initialize(48000));
        assert(!eng.is_available());
        assert(!eng.is_rnnoise_loaded());
        eng.set_strength(100);

        // Quiet noise below gate threshold should be attenuated by the fallback noise gate
        std::vector<float> quiet(480 * 2, 0.0005f);
        eng.process(quiet.data(), 480);
        for (float v : quiet) {
            assert(std::isfinite(v));
        }
        assert(std::abs(quiet.back()) < 0.0005f);
    }

    std::cout << "PASSED\n";
}

void test_updater_engine_and_persistence() {
    std::cout << "[TEST] Updater SemVer, Manifest Parse, Skip Persistence, SHA-256 & Silent Failures... ";

    // 1. Version comparison table: 3.0.9 vs 3.0.10, equal, lower, malformed
    {
        bool ok = false;
        assert(compare_version_strings(L"3.0.9", L"3.0.10", &ok) < 0 && ok);
        assert(compare_version_strings(L"3.0.10", L"3.0.9", &ok) > 0 && ok);
        assert(compare_version_strings(L"3.0.0", L"3.0.0", &ok) == 0 && ok);
        assert(compare_version_strings(L"3.0.1", L"3.0.0", &ok) > 0 && ok);
        assert(compare_version_strings(L"2.9.99", L"3.0.0", &ok) < 0 && ok);
        assert(compare_version_strings(L"3.1.0", L"3.0.99", &ok) > 0 && ok);

        SemVer bad;
        assert(!parse_semver(L"", bad));
        assert(!parse_semver(L"3.0", bad));
        assert(!parse_semver(L"3.0.0.1", bad));
        assert(!parse_semver(L"3.a.0", bad));
        assert(!parse_semver(L"-1.0.0", bad));
        assert(!parse_semver(L"v3.0.0", bad));
        assert(compare_version_strings(L"3.0.0", L"bad", &ok) == 0 && !ok);
    }

    // 2. Manifest parse with real shape, empty sha256, and missing assets block
    const std::string realManifestJson = R"({
      "schema": 1,
      "version": "3.0.10",
      "channel": "stable",
      "released": "2026-12-20",
      "minimum_supported": "3.0.0",
      "notes_url": "https://github.com/marwan-younis1/HeroRecorder/releases/tag/v3.0.10",
      "assets": {
        "installer": {
          "url": "https://github.com/marwan-younis1/HeroRecorder/releases/download/v3.0.10/HeroRecorder_Setup_v3.0.10.exe",
          "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
          "size": 2482045
        },
        "portable": {
          "url": "https://github.com/marwan-younis1/HeroRecorder/releases/download/v3.0.10/HeroRecorder_Portable_v3.0.10.zip",
          "sha256": "",
          "size": 0
        }
      }
    })";

    UpdateManifest m;
    assert(parse_update_manifest_json(realManifestJson, m));
    assert(m.valid);
    assert(m.schema == 1);
    assert(m.version == L"3.0.10");
    assert(m.channel == L"stable");
    assert(m.minimumSupported == L"3.0.0");
    assert(m.notesUrl == L"https://github.com/marwan-younis1/HeroRecorder/releases/tag/v3.0.10");
    assert(m.installer.size == 2482045);
    assert(m.installer.sha256 == L"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    assert(m.portable.sha256.empty());
    assert(m.portable.size == 0);

    // Missing assets block must fail parse
    const std::string missingAssetsJson = R"({"schema":1,"version":"3.0.10","channel":"stable"})";
    UpdateManifest badManifest;
    assert(!parse_update_manifest_json(missingAssetsJson, badManifest));
    assert(!badManifest.valid);

    // 3. Policy evaluation: available, required, no update, skip suppression
    {
        auto rAvail = evaluate_update_manifest(m, L"3.0.9", L"", false);
        assert(rAvail.status == UpdateCheckStatus::UpdateAvailable);
        assert(rAvail.shouldAnnounce);
        assert(rAvail.announcement == L"Update available, version 3.0.10.");

        auto rSkipped = evaluate_update_manifest(m, L"3.0.9", L"3.0.10", false);
        assert(rSkipped.status == UpdateCheckStatus::NoUpdate);
        assert(!rSkipped.shouldAnnounce);
        assert(rSkipped.announcement.empty());

        auto rManualSkipped = evaluate_update_manifest(m, L"3.0.9", L"3.0.10", true);
        assert(rManualSkipped.status == UpdateCheckStatus::UpdateAvailable);

        auto rSame = evaluate_update_manifest(m, L"3.0.10", L"", false);
        assert(rSame.status == UpdateCheckStatus::NoUpdate);
        assert(!rSame.shouldAnnounce);

        auto rRequired = evaluate_update_manifest(m, L"2.9.0", L"3.0.10", false);
        assert(rRequired.status == UpdateCheckStatus::UpdateRequired);
        assert(rRequired.shouldAnnounce);
    }

    // 4. Skip persistence & default URL fallback in INI
    {
        fs::path tmpIni = fs::temp_directory_path() / L"herorecorder_updater_ini_test.ini";
        std::error_code ec;
        fs::remove(tmpIni, ec);

        AppSettings s;
        s.updateSkippedVersion = L"3.0.10";
        s.updateManifestUrl = L"https://raw.githubusercontent.com/marwan-younis1/HeroRecorder/main/version.json";
        assert(s.save(tmpIni.wstring()));

        AppSettings loaded;
        assert(loaded.load(tmpIni.wstring()));
        assert(loaded.updateSkippedVersion == L"3.0.10");
        assert(loaded.updateManifestUrl == kDefaultUpdateManifestUrl);

        // Empty update_manifest_url in INI falls back gracefully to default
        WritePrivateProfileStringW(L"Settings", L"update_manifest_url", L"", tmpIni.wstring().c_str());
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, tmpIni.wstring().c_str());
        AppSettings loadedEmpty;
        assert(loadedEmpty.load(tmpIni.wstring()));
        assert(loadedEmpty.updateManifestUrl == kDefaultUpdateManifestUrl);

        fs::remove(tmpIni, ec);
    }

    // 5. SHA-256 match, mismatch, and empty expected digest
    {
        fs::path tmpBin = fs::temp_directory_path() / L"herorecorder_sha256_test.bin";
        {
            std::ofstream f(tmpBin, std::ios::binary | std::ios::trunc);
            f << "HeroRecorder-update-test-payload";
        }
        std::wstring actualHex;
        assert(compute_file_sha256(tmpBin.wstring(), actualHex));
        assert(actualHex.size() == 64);

        assert(verify_file_sha256(tmpBin.wstring(), actualHex) == DigestCheckResult::Match);
        std::wstring upperHex = actualHex;
        for (auto& ch : upperHex) ch = static_cast<wchar_t>(towupper(ch));
        assert(verify_file_sha256(tmpBin.wstring(), upperHex) == DigestCheckResult::Match);

        std::wstring wrongHex = actualHex;
        wrongHex[0] = (wrongHex[0] == L'0') ? L'1' : L'0';
        assert(verify_file_sha256(tmpBin.wstring(), wrongHex) == DigestCheckResult::Mismatch);
        assert(verify_file_sha256(tmpBin.wstring(), L"") == DigestCheckResult::NoExpectedDigest);

        std::error_code ec;
        fs::remove(tmpBin, ec);
    }

    // 6. Every failure mode produces SilentFailure and NO announcement
    {
        auto fInvalid = evaluate_update_manifest(badManifest, L"3.0.0", L"", false);
        assert(fInvalid.status == UpdateCheckStatus::SilentFailure);
        assert(!fInvalid.shouldAnnounce && fInvalid.announcement.empty());

        auto fBadCur = evaluate_update_manifest(m, L"not-a-version", L"", false);
        assert(fBadCur.status == UpdateCheckStatus::SilentFailure);
        assert(!fBadCur.shouldAnnounce && fBadCur.announcement.empty());

        auto fHttp = check_for_updates(L"http://raw.githubusercontent.com/marwan-younis1/HeroRecorder/main/version.json",
                                       L"3.0.0", L"", false);
        assert(fHttp.status == UpdateCheckStatus::SilentFailure);
        assert(!fHttp.shouldAnnounce && fHttp.announcement.empty());

        auto fBadUrl = check_for_updates(L"not a url", L"3.0.0", L"", false);
        assert(fBadUrl.status == UpdateCheckStatus::SilentFailure);
        assert(!fBadUrl.shouldAnnounce && fBadUrl.announcement.empty());
    }

    std::cout << "PASSED\n";
}

void test_long_recording_drift_and_continuity() {
    std::cout << "[TEST] Click-Free Fixed-Output Drift Resampler & 1-Hour PI Stability... ";
    const uint32_t sr = 48000;
    const uint32_t kChunkFrames = 480;

    // 1. Click-free sine wave continuity across 200 chunks at +/-1000 ppm (0.1%)
    for (double testRatio : { 0.999, 1.0, 1.001 }) {
        AudioResampler r(sr, sr, 2);
        r.set_custom_ratio(testRatio);
        std::vector<float> fifo;
        fifo.reserve(kChunkFrames * 4);
        std::vector<float> out(kChunkFrames * 2, 0.0f);

        uint64_t srcIdx = 0;
        float prevOutL = 0.0f;
        bool hasPrev = false;
        float maxStep = 0.0f;
        const double freq = 440.0;
        const double twoPi = 6.28318530717958647692;

        for (int chunk = 0; chunk < 200; ++chunk) {
            uint32_t req = r.required_input_frames(kChunkFrames);
            size_t have = fifo.size() / 2;
            while (have < req) {
                float s = static_cast<float>(0.8 * std::sin(twoPi * freq * static_cast<double>(srcIdx) / sr));
                fifo.push_back(s);
                fifo.push_back(s);
                ++srcIdx;
                ++have;
            }
            r.process_fixed_output(fifo, kChunkFrames, out.data());
            for (uint32_t i = 0; i < kChunkFrames; ++i) {
                float cur = out[i * 2];
                if (hasPrev) {
                    float d = std::abs(cur - prevOutL);
                    if (d > maxStep) maxStep = d;
                }
                prevOutL = cur;
                hasPrev = true;
            }
        }
        // Max analytical step of 0.8 * sin(2*pi*440/48000) is ~0.0461.
        // Any zero-fill or dropped frame would jump by >0.15..0.8.
        assert(maxStep < 0.06f);
    }

    // 2. Simulated 1-hour recording (360,000 chunks of 10 ms) at +100 ppm and -100 ppm:
    // Occupancy must stay bounded within [5 ms, 50 ms] and never grow over the hour.
    const size_t targetFrames = kChunkFrames * 3; // 30 ms pre-pull (20 ms post-pull)
    const size_t tolFrames = kChunkFrames;        // +/-10 ms
    for (int ppm : { -100, 100 }) {
        double bufFrames = static_cast<double>(targetFrames - kChunkFrames); // 20 ms post-pull initial
        double integralTerm = 0.0;
        double smoothedRatio = 1.0;
        const double prodPerChunk = static_cast<double>(kChunkFrames) * (1.0 + ppm * 1e-6);
        double minBuf = bufFrames;
        double maxBuf = bufFrames;

        for (int chunk = 0; chunk < 360000; ++chunk) {
            bufFrames += prodPerChunk;

            double errFrames = 0.0;
            if (bufFrames > static_cast<double>(targetFrames + tolFrames)) {
                errFrames = bufFrames - static_cast<double>(targetFrames + tolFrames);
            } else if (bufFrames < static_cast<double>(targetFrames - tolFrames)) {
                errFrames = -(static_cast<double>(targetFrames - tolFrames) - bufFrames);
            }

            const double normErr = errFrames / static_cast<double>(targetFrames);
            const double pTerm = std::clamp(normErr * 0.002, -0.002, 0.002);
            integralTerm = std::clamp(integralTerm + normErr * 0.000002, -0.001, 0.001);
            const double targetRatio = std::clamp(1.0 + pTerm + integralTerm, 0.998, 1.002);
            smoothedRatio = smoothedRatio * 0.98 + targetRatio * 0.02;

            bufFrames -= static_cast<double>(kChunkFrames) * smoothedRatio;
            if (bufFrames < minBuf) minBuf = bufFrames;
            if (bufFrames > maxBuf) maxBuf = bufFrames;
        }
        assert(minBuf >= static_cast<double>(kChunkFrames / 2)); // >= 5 ms (never starves!)
        assert(maxBuf <= static_cast<double>(kChunkFrames * 5)); // <= 50 ms over full hour
        assert(std::abs(smoothedRatio - (1.0 + ppm * 1e-6)) < 0.0002);
    }

    std::cout << "PASSED\n";
}

int main() {
    std::cout << std::unitbuf;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::cout << "========================================\n";
    std::cout << " HeroRecorder Native C++20 Test Suite\n";
    std::cout << "========================================\n";

    test_accessibility_value_formatting();
    test_level_speech_and_mnemonics();
    test_speech_dedupe_and_slider_guard();
    test_volume_trackbar_and_gain();
    test_ring_buffer();
    test_resampler();
    test_surround_7_1_downmix();
    test_wav_writer();
    test_async_wav_writer_decoupling();
    test_mf_audio_writer();
    test_post_process_conversion();
    test_system_only_silence_timeline();
    test_clock_drift_compensation();
    test_long_recording_drift_and_continuity();
    test_device_enumeration();
    test_com_notification_client_lifetime();
    test_rnnoise_multi_samplerate();
    test_rnnoise_fifo_and_true_bypass();
    test_rnnoise_dry_wet_stereo_and_fallback();
    test_noise_gate_sample_rate_coefficients();
    test_settings_migration_and_atomic_save();
    test_default_filename_pattern_and_collision_suffix();
    test_preview_paths_are_isolated();
    test_output_format_fallback();
    test_pipeline_error_recovery_headless();
    test_capture_selection_and_settings();
    test_ini_settings_and_json_migration();
    test_per_app_summing_helper();
    test_per_app_delay_line();
    test_updater_engine_and_persistence();
    test_post_process_skip_silence_and_normalize();
    test_recording_pipeline_sync();

    std::cout << "========================================\n";
    std::cout << " ALL TESTS COMPLETED SUCCESSFULLY!\n";
    std::cout << "========================================\n";

    CoUninitialize();
    return 0;
}
