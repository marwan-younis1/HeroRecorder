#include "audio_device_manager.hpp"
#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>
#include <iostream>

#include <atomic>

namespace herorecorder {

static std::atomic<int> s_liveClients{0};

int AudioDeviceManager::get_live_notification_clients_count() {
    return s_liveClients.load(std::memory_order_relaxed);
}

class AudioDeviceNotificationClient : public IMMNotificationClient {
public:
    explicit AudioDeviceNotificationClient(AudioDeviceManager* manager)
        : manager_(manager), refCount_(1) {
        s_liveClients.fetch_add(1, std::memory_order_relaxed);
    }

    virtual ~AudioDeviceNotificationClient() {
        s_liveClients.fetch_sub(1, std::memory_order_relaxed);
    }

    void detach_manager() {
        std::lock_guard<std::mutex> lock(clientMutex_);
        manager_ = nullptr;
    }

    // IUnknown methods
    ULONG STDMETHODCALLTYPE AddRef() override {
        return InterlockedIncrement(&refCount_);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG count = InterlockedDecrement(&refCount_);
        if (count == 0) {
            delete this;
        }
        return count;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, VOID** ppvInterface) override {
        if (riid == __uuidof(IUnknown)) {
            *ppvInterface = static_cast<IUnknown*>(this);
        } else if (riid == __uuidof(IMMNotificationClient)) {
            *ppvInterface = static_cast<IMMNotificationClient*>(this);
        } else {
            *ppvInterface = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    // IMMNotificationClient methods
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR pwstrDeviceId) override {
        if (role != eConsole && role != eMultimedia) {
            return S_OK;
        }
        AudioDeviceManager::DeviceChangeCallback cb;
        {
            std::lock_guard<std::mutex> lock(clientMutex_);
            if (manager_) {
                cb = manager_->get_device_change_callback_copy();
            }
        }
        if (cb) {
            bool isCapture = (flow == eCapture);
            cb(isCapture, pwstrDeviceId ? std::wstring(pwstrDeviceId) : std::wstring());
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    std::mutex clientMutex_;
    AudioDeviceManager* manager_{nullptr};
    LONG refCount_{1};
};

AudioDeviceManager::AudioDeviceManager() = default;

AudioDeviceManager::~AudioDeviceManager() {
    shutdown();
}

bool AudioDeviceManager::initialize() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (initialized_) return true;

    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(enumerator_.GetAddressOf()));
    if (FAILED(hr) || !enumerator_) {
        return false;
    }

    auto* client = new AudioDeviceNotificationClient(this);
    notificationClient_.Attach(client);
    HRESULT hrReg = enumerator_->RegisterEndpointNotificationCallback(notificationClient_.Get());
    if (FAILED(hrReg)) {
        notificationClient_->detach_manager();
        notificationClient_.Reset();
        enumerator_.Reset();
        return false;
    }

    initialized_ = true;
    return true;
}

void AudioDeviceManager::shutdown() {
    ComPtr<AudioDeviceNotificationClient> client;
    ComPtr<IMMDeviceEnumerator> enumerator;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        if (!initialized_) return;
        client = std::move(notificationClient_);
        enumerator = std::move(enumerator_);
        initialized_ = false;
    }

    if (client) {
        client->detach_manager();
        if (enumerator) {
            enumerator->UnregisterEndpointNotificationCallback(client.Get());
        }
        client.Reset();
    }
    enumerator.Reset();
}

void AudioDeviceManager::set_device_change_callback(DeviceChangeCallback callback) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    changeCallback_ = std::move(callback);
}

AudioDeviceManager::DeviceChangeCallback AudioDeviceManager::get_device_change_callback_copy() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return changeCallback_;
}

void AudioDeviceManager::on_default_device_changed(EDataFlow flow, ERole role, LPCWSTR pwstrDeviceId) {
    (void)role;
    DeviceChangeCallback cb;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        cb = changeCallback_;
    }

    if (cb) {
        bool isCapture = (flow == eCapture);
        cb(isCapture, pwstrDeviceId ? std::wstring(pwstrDeviceId) : std::wstring());
    }
}

static AudioDevice create_device_info(IMMDevice* endpoint, bool isCapture, const std::wstring& defaultId) {
    AudioDevice device{};
    device.isCapture = isCapture;

    LPWSTR strId = nullptr;
    if (SUCCEEDED(endpoint->GetId(&strId)) && strId) {
        device.id = strId;
        device.isDefault = (device.id == defaultId);
        CoTaskMemFree(strId);
    }

    ComPtr<IPropertyStore> props;
    if (SUCCEEDED(endpoint->OpenPropertyStore(STGM_READ, props.GetAddressOf())) && props) {
        PROPVARIANT var;
        PropVariantInit(&var);
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &var)) && var.vt == VT_LPWSTR && var.pwszVal) {
            device.name = var.pwszVal;
        }
        PropVariantClear(&var);
    }

    if (device.name.empty()) {
        device.name = isCapture ? L"Default Microphone" : L"Default Audio Device";
    }

    return device;
}

std::wstring AudioDeviceManager::get_default_capture_device_id() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!enumerator_) return L"";

    ComPtr<IMMDevice> defaultDevice;
    HRESULT hr = enumerator_->GetDefaultAudioEndpoint(eCapture, eConsole, defaultDevice.GetAddressOf());
    if (FAILED(hr) || !defaultDevice) {
        hr = enumerator_->GetDefaultAudioEndpoint(eCapture, eMultimedia, defaultDevice.GetAddressOf());
    }

    if (SUCCEEDED(hr) && defaultDevice) {
        LPWSTR strId = nullptr;
        if (SUCCEEDED(defaultDevice->GetId(&strId)) && strId) {
            std::wstring id = strId;
            CoTaskMemFree(strId);
            return id;
        }
    }
    return L"";
}

std::wstring AudioDeviceManager::get_default_render_device_id() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!enumerator_) return L"";

    ComPtr<IMMDevice> defaultDevice;
    HRESULT hr = enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, defaultDevice.GetAddressOf());
    if (FAILED(hr) || !defaultDevice) {
        hr = enumerator_->GetDefaultAudioEndpoint(eRender, eMultimedia, defaultDevice.GetAddressOf());
    }

    if (SUCCEEDED(hr) && defaultDevice) {
        LPWSTR strId = nullptr;
        if (SUCCEEDED(defaultDevice->GetId(&strId)) && strId) {
            std::wstring id = strId;
            CoTaskMemFree(strId);
            return id;
        }
    }
    return L"";
}

std::vector<AudioDevice> AudioDeviceManager::get_capture_devices() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    std::vector<AudioDevice> devices;
    if (!enumerator_) return devices;

    std::wstring defaultId = get_default_capture_device_id();

    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator_->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, collection.GetAddressOf())) || !collection) {
        return devices;
    }

    UINT count = 0;
    collection->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> endpoint;
        if (SUCCEEDED(collection->Item(i, endpoint.GetAddressOf())) && endpoint) {
            devices.push_back(create_device_info(endpoint.Get(), true, defaultId));
        }
    }

    return devices;
}

std::vector<AudioDevice> AudioDeviceManager::get_render_devices() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    std::vector<AudioDevice> devices;
    if (!enumerator_) return devices;

    std::wstring defaultId = get_default_render_device_id();

    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator_->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.GetAddressOf())) || !collection) {
        return devices;
    }

    UINT count = 0;
    collection->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> endpoint;
        if (SUCCEEDED(collection->Item(i, endpoint.GetAddressOf())) && endpoint) {
            devices.push_back(create_device_info(endpoint.Get(), false, defaultId));
        }
    }

    return devices;
}

AudioDevice AudioDeviceManager::get_device_by_id(const std::wstring& idOrName, bool isCapture) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    AudioDevice dev{};
    dev.isCapture = isCapture;

    if (!enumerator_) return dev;

    std::wstring defaultId = isCapture ? get_default_capture_device_id() : get_default_render_device_id();

    ComPtr<IMMDevice> endpoint;
    if (!idOrName.empty()) {
        // Try getting by endpoint ID
        HRESULT hr = enumerator_->GetDevice(idOrName.c_str(), endpoint.GetAddressOf());
        if (SUCCEEDED(hr) && endpoint) {
            DWORD devState = 0;
            bool flowMatches = true;
            ComPtr<IMMEndpoint> mmEp;
            if (SUCCEEDED(endpoint.As(&mmEp)) && mmEp) {
                EDataFlow epFlow = eRender;
                if (SUCCEEDED(mmEp->GetDataFlow(&epFlow))) {
                    flowMatches = ((epFlow == eCapture) == isCapture);
                }
            }
            if (flowMatches && SUCCEEDED(endpoint->GetState(&devState)) && devState == DEVICE_STATE_ACTIVE) {
                return create_device_info(endpoint.Get(), isCapture, defaultId);
            }
            endpoint.Reset();
        }

        // Try matching by friendly name among active devices
        auto list = isCapture ? get_capture_devices() : get_render_devices();
        for (const auto& d : list) {
            if (d.name == idOrName || d.id == idOrName) {
                return d;
            }
        }
    }

    // Fall back to default endpoint
    HRESULT hr = enumerator_->GetDefaultAudioEndpoint(isCapture ? eCapture : eRender, eConsole, endpoint.GetAddressOf());
    if (FAILED(hr) || !endpoint) {
        enumerator_->GetDefaultAudioEndpoint(isCapture ? eCapture : eRender, eMultimedia, endpoint.GetAddressOf());
    }

    if (endpoint) {
        return create_device_info(endpoint.Get(), isCapture, defaultId);
    }

    return dev;
}

} // namespace herorecorder
