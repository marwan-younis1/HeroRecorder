#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <functional>
#include <mutex>
#include "audio_types.hpp"

namespace herorecorder {

using Microsoft::WRL::ComPtr;

class AudioDeviceNotificationClient;

class AudioDeviceManager {
public:
    using DeviceChangeCallback = std::function<void(bool isCapture, const std::wstring& newDefaultId)>;

    AudioDeviceManager();
    ~AudioDeviceManager();

    bool initialize();
    void shutdown();

    std::vector<AudioDevice> get_capture_devices();
    std::vector<AudioDevice> get_render_devices();

    std::wstring get_default_capture_device_id();
    std::wstring get_default_render_device_id();

    AudioDevice get_device_by_id(const std::wstring& idOrName, bool isCapture);

    void set_device_change_callback(DeviceChangeCallback callback);

    static int get_live_notification_clients_count();

private:
    friend class AudioDeviceNotificationClient;
    DeviceChangeCallback get_device_change_callback_copy();
    void on_default_device_changed(EDataFlow flow, ERole role, LPCWSTR pwstrDeviceId);

    ComPtr<IMMDeviceEnumerator> enumerator_;
    ComPtr<AudioDeviceNotificationClient> notificationClient_;
    std::recursive_mutex mutex_;
    DeviceChangeCallback changeCallback_;
    bool initialized_{false};
};

} // namespace herorecorder
