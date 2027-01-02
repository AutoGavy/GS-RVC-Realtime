#include "audio/WasapiEngine.hpp"

#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmreg.h>
#include <ksmedia.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cwctype>

namespace gs {
namespace {

constexpr uint32_t kPreferredSampleRate = 48000;

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
    ComPtr& operator=(ComPtr&& other) noexcept
    {
        if (this != &other) {
            reset();
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }

    void reset(T* p = nullptr) noexcept
    {
        if (ptr_)
            ptr_->Release();
        ptr_ = p;
    }

    T* get() const noexcept { return ptr_; }
    T* operator->() const noexcept { return ptr_; }
    T** put() noexcept { reset(); return &ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

private:
    T* ptr_ = nullptr;
};

struct CoTaskMemGuard {
    void* ptr = nullptr;
    ~CoTaskMemGuard()
    {
        if (ptr)
            CoTaskMemFree(ptr);
    }
};

struct ScopedComInit {
    HRESULT hr = E_FAIL;
    explicit ScopedComInit(DWORD flags = COINIT_MULTITHREADED)
    {
        hr = CoInitializeEx(nullptr, flags);
    }
    ~ScopedComInit()
    {
        if (SUCCEEDED(hr))
            CoUninitialize();
    }
};

std::wstring toLower(std::wstring text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return text;
}

std::wstring getDeviceFriendlyName(IMMDevice* device)
{
    if (!device)
        return {};
    ComPtr<IPropertyStore> store;
    if (FAILED(device->OpenPropertyStore(STGM_READ, store.put())))
        return {};
    PROPVARIANT var;
    PropVariantInit(&var);
    std::wstring name;
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &var))) {
        if (var.vt == VT_LPWSTR && var.pwszVal != nullptr)
            name = var.pwszVal;
    }
    PropVariantClear(&var);
    return name;
}

std::wstring getDeviceId(IMMDevice* device)
{
    if (!device)
        return {};
    LPWSTR rawId = nullptr;
    if (FAILED(device->GetId(&rawId)) || !rawId)
        return {};
    std::wstring id(rawId);
    CoTaskMemFree(rawId);
    return id;
}

std::vector<AudioDeviceInfo> enumerateEndpoints(EDataFlow flow)
{
    ScopedComInit com(COINIT_MULTITHREADED);
    std::vector<AudioDeviceInfo> list;

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put())))) {
        return list;
    }

    std::wstring defaultId;
    std::wstring defaultName;
    {
        ComPtr<IMMDevice> defDev;
        const ERole role = (flow == eCapture) ? eCommunications : eConsole;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, role, defDev.put()))
            || SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, defDev.put()))) {
            defaultId = getDeviceId(defDev.get());
            defaultName = getDeviceFriendlyName(defDev.get());
        }
    }

    AudioDeviceInfo defEntry;
    defEntry.id.clear();
    defEntry.isDefault = true;
    defEntry.name = (flow == eCapture ? L"System Default (" : L"System Default (")
        + (defaultName.empty() ? L"None" : defaultName) + L")";
    list.push_back(std::move(defEntry));

    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, collection.put())))
        return list;

    UINT count = 0;
    if (FAILED(collection->GetCount(&count)))
        return list;

    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(collection->Item(i, dev.put())) || !dev)
            continue;
        AudioDeviceInfo info;
        info.id = getDeviceId(dev.get());
        info.name = getDeviceFriendlyName(dev.get());
        info.isDefault = (!defaultId.empty() && info.id == defaultId);
        if (!info.id.empty() && !info.name.empty())
            list.push_back(std::move(info));
    }
    return list;
}

bool resolveEndpoint(IMMDeviceEnumerator* enumerator, EDataFlow flow,
                     const std::wstring& deviceId, const std::wstring& nameHint,
                     ComPtr<IMMDevice>& outDevice, std::wstring& resolvedName)
{
    if (!deviceId.empty()) {
        ComPtr<IMMDevice> dev;
        if (SUCCEEDED(enumerator->GetDevice(deviceId.c_str(), dev.put())) && dev) {
            DWORD state = 0;
            if (SUCCEEDED(dev->GetState(&state)) && state == DEVICE_STATE_ACTIVE) {
                resolvedName = getDeviceFriendlyName(dev.get());
                outDevice = std::move(dev);
                return true;
            }
        }
    }

    if (!nameHint.empty()) {
        ComPtr<IMMDeviceCollection> collection;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, collection.put()))) {
            UINT count = 0;
            collection->GetCount(&count);
            const std::wstring hintLower = toLower(nameHint);
            ComPtr<IMMDevice> partialMatch;
            std::wstring partialName;
            for (UINT i = 0; i < count; ++i) {
                ComPtr<IMMDevice> dev;
                if (FAILED(collection->Item(i, dev.put())) || !dev)
                    continue;
                const std::wstring name = getDeviceFriendlyName(dev.get());
                const std::wstring nameLower = toLower(name);
                if (nameLower == hintLower) {
                    resolvedName = name;
                    outDevice = std::move(dev);
                    return true;
                }
                if (!partialMatch && nameLower.find(hintLower) != std::wstring::npos) {
                    partialMatch = std::move(dev);
                    partialName = name;
                }
            }
            if (partialMatch) {
                resolvedName = partialName;
                outDevice = std::move(partialMatch);
                return true;
            }
        }
    }

    // Fallback to Windows default endpoint (only when no specific ID was forced or hint empty).
    if (deviceId.empty()) {
        const ERole role = (flow == eCapture) ? eCommunications : eConsole;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, role, outDevice.put()))
            || SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, outDevice.put()))) {
            resolvedName = getDeviceFriendlyName(outDevice.get());
            return true;
        }
    }
    return false;
}

bool isFloat32Format(const WAVEFORMATEX* fmt) noexcept
{
    if (!fmt || fmt->wBitsPerSample != 32)
        return false;
    if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
        return true;
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
        return IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != FALSE;
    }
    return false;
}

WAVEFORMATEXTENSIBLE buildFloatFormat(const WAVEFORMATEX* mixFmt, const uint32_t sampleRate) noexcept
{
    WAVEFORMATEXTENSIBLE fmt {};
    const WORD channels = mixFmt ? std::clamp<WORD>(mixFmt->nChannels, 1, 8) : 2;
    fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    fmt.Format.nChannels = channels;
    fmt.Format.nSamplesPerSec = sampleRate;
    fmt.Format.wBitsPerSample = 32;
    fmt.Format.nBlockAlign = static_cast<WORD>(channels * sizeof(float));
    fmt.Format.nAvgBytesPerSec = sampleRate * fmt.Format.nBlockAlign;
    fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    fmt.Samples.wValidBitsPerSample = 32;
    fmt.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

    if (mixFmt && mixFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mixFmt->cbSize >= 22) {
        const auto* mixExt = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mixFmt);
        fmt.dwChannelMask = mixExt->dwChannelMask;
    } else if (channels == 1) {
        fmt.dwChannelMask = SPEAKER_FRONT_CENTER;
    } else if (channels == 2) {
        fmt.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    } else {
        fmt.dwChannelMask = 0;
    }
    return fmt;
}

bool initAudioClient(IMMDevice* device, const uint32_t preferredSampleRate, HANDLE eventHandle,
                     ComPtr<IAudioClient>& outClient, uint32_t& outSampleRate,
                     uint32_t& outChannels, uint32_t& outBufferFrames, HRESULT& outHr)
{
    outHr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                             reinterpret_cast<void**>(outClient.put()));
    if (FAILED(outHr) || !outClient)
        return false;

    WAVEFORMATEX* mixFmt = nullptr;
    outHr = outClient->GetMixFormat(&mixFmt);
    CoTaskMemGuard mixGuard {mixFmt};
    if (FAILED(outHr) || !mixFmt)
        return false;

    const DWORD autoConvertFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK
        | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
        | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

    WAVEFORMATEXTENSIBLE desired = buildFloatFormat(mixFmt, preferredSampleRate);
    outHr = outClient->Initialize(AUDCLNT_SHAREMODE_SHARED, autoConvertFlags,
                                  0, 0, &desired.Format, nullptr);
    if (SUCCEEDED(outHr)) {
        outSampleRate = preferredSampleRate;
        outChannels = desired.Format.nChannels;
    } else {
        // Fallback: native mix sample rate with float32 conversion or direct mix format.
        outClient.reset();
        outHr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                 reinterpret_cast<void**>(outClient.put()));
        if (FAILED(outHr) || !outClient)
            return false;

        if (isFloat32Format(mixFmt)) {
            outHr = outClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                          AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                          0, 0, mixFmt, nullptr);
            if (FAILED(outHr))
                return false;
            outSampleRate = mixFmt->nSamplesPerSec;
            outChannels = mixFmt->nChannels;
        } else {
            desired = buildFloatFormat(mixFmt, mixFmt->nSamplesPerSec);
            outHr = outClient->Initialize(AUDCLNT_SHAREMODE_SHARED, autoConvertFlags,
                                          0, 0, &desired.Format, nullptr);
            if (FAILED(outHr))
                return false;
            outSampleRate = desired.Format.nSamplesPerSec;
            outChannels = desired.Format.nChannels;
        }
    }

    outHr = outClient->SetEventHandle(eventHandle);
    if (FAILED(outHr))
        return false;

    UINT32 bufferFrames = 0;
    outHr = outClient->GetBufferSize(&bufferFrames);
    if (FAILED(outHr) || bufferFrames == 0)
        return false;

    outBufferFrames = bufferFrames;
    return true;
}

void updateAtomicMax(std::atomic<float>& target, const float value) noexcept
{
    float prev = target.load(std::memory_order_relaxed);
    while (value > prev && !target.compare_exchange_weak(prev, value, std::memory_order_relaxed)) {
    }
}

std::wstring formatHresult(HRESULT hr)
{
    wchar_t buf[32] {};
    swprintf_s(buf, L"0x%08X", static_cast<uint32_t>(hr));
    return buf;
}

} // namespace

class WasapiEngine::NotificationClient final : public IMMNotificationClient {
public:
    explicit NotificationClient(WasapiEngine& owner) : owner_(owner) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++refCount_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const auto count = --refCount_;
        if (count == 0)
            delete this;
        return static_cast<ULONG>(count);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override
    {
        if (!ppvObject)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *ppvObject = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD) override
    {
        owner_.deviceListChanged_.store(true, std::memory_order_release);
        if (shouldReconnectForDevice(pwstrDeviceId))
            owner_.requestReconnect();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override
    {
        owner_.deviceListChanged_.store(true, std::memory_order_release);
        if (!owner_.streamsActive_.load(std::memory_order_acquire))
            owner_.requestReconnect();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR pwstrDeviceId) override
    {
        owner_.deviceListChanged_.store(true, std::memory_order_release);
        if (shouldReconnectForDevice(pwstrDeviceId))
            owner_.requestReconnect();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
    {
        owner_.deviceListChanged_.store(true, std::memory_order_release);
        const bool relevantCapture = (flow == eCapture && (role == eCommunications || role == eConsole));
        const bool relevantRender = (flow == eRender && role == eConsole);
        if (!relevantCapture && !relevantRender)
            return S_OK;
        std::lock_guard<std::mutex> lock(owner_.configMutex_);
        if ((relevantCapture && owner_.inputDeviceId_.empty())
            || (relevantRender && owner_.outputDeviceId_.empty())) {
            owner_.requestReconnect();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override
    {
        return S_OK;
    }

private:
    bool shouldReconnectForDevice(LPCWSTR deviceId) const
    {
        if (!owner_.streamsActive_.load(std::memory_order_acquire))
            return true;
        if (!deviceId || deviceId[0] == L'\0')
            return false;
        std::lock_guard<std::mutex> lock(owner_.configMutex_);
        return owner_.activeInputId_ == deviceId || owner_.activeOutputId_ == deviceId;
    }

    WasapiEngine& owner_;
    std::atomic<long> refCount_ {1};
};

struct WasapiEngine::ActiveStream {
    ComPtr<IAudioClient> captureClient;
    ComPtr<IAudioCaptureClient> captureService;
    ComPtr<IAudioClient> renderClient;
    ComPtr<IAudioRenderClient> renderService;

    HANDLE captureEvent = nullptr;
    HANDLE renderEvent = nullptr;
    HANDLE stopEvent = nullptr;

    uint32_t sampleRate = kPreferredSampleRate;
    uint32_t captureChannels = 1;
    uint32_t renderChannels = 2;
    uint32_t captureBufferFrames = 0;
    uint32_t renderBufferFrames = 0;

    std::wstring inputName;
    std::wstring outputName;

    std::thread captureThread;
    std::thread renderThread;
    bool open = false;

    ~ActiveStream()
    {
        if (captureEvent) CloseHandle(captureEvent);
        if (renderEvent) CloseHandle(renderEvent);
        if (stopEvent) CloseHandle(stopEvent);
    }
};

WasapiEngine::WasapiEngine(rvc::WorkerClient& worker)
    : worker_(worker)
{
    supervisorWakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

WasapiEngine::~WasapiEngine()
{
    stop();
    if (supervisorWakeEvent_) {
        CloseHandle(static_cast<HANDLE>(supervisorWakeEvent_));
        supervisorWakeEvent_ = nullptr;
    }
}

void WasapiEngine::wakeSupervisor() noexcept
{
    if (supervisorWakeEvent_)
        SetEvent(static_cast<HANDLE>(supervisorWakeEvent_));
}

std::vector<AudioDeviceInfo> WasapiEngine::enumerateInputDevices()
{
    return enumerateEndpoints(eCapture);
}

std::vector<AudioDeviceInfo> WasapiEngine::enumerateOutputDevices()
{
    return enumerateEndpoints(eRender);
}

void WasapiEngine::start()
{
    if (supervisorThread_.joinable())
        return;
    stopSupervisor_.store(false, std::memory_order_release);
    reconnectRequested_.store(true, std::memory_order_release);
    supervisorThread_ = std::thread(&WasapiEngine::supervisorMain, this);
}

void WasapiEngine::stop()
{
    stopSupervisor_.store(true, std::memory_order_release);
    wakeSupervisor();
    if (supervisorThread_.joinable())
        supervisorThread_.join();
}

void WasapiEngine::setDevices(const std::wstring& inputId, const std::wstring& inputNameHint,
                              const std::wstring& outputId, const std::wstring& outputNameHint)
{
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        if (inputDeviceId_ == inputId && inputDeviceNameHint_ == inputNameHint
            && outputDeviceId_ == outputId && outputDeviceNameHint_ == outputNameHint) {
            return;
        }
        inputDeviceId_ = inputId;
        inputDeviceNameHint_ = inputNameHint;
        outputDeviceId_ = outputId;
        outputDeviceNameHint_ = outputNameHint;
    }
    reconnectRequested_.store(true, std::memory_order_release);
    wakeSupervisor();
}

void WasapiEngine::requestReconnect()
{
    reconnectRequested_.store(true, std::memory_order_release);
    wakeSupervisor();
}

void WasapiEngine::setEngineRequested(const bool requested) noexcept
{
    if (engineRequested_.exchange(requested, std::memory_order_release) != requested)
        wakeSupervisor();
}

void WasapiEngine::setOffPassthrough(const bool passthrough) noexcept
{
    if (offPassthrough_.exchange(passthrough, std::memory_order_release) != passthrough)
        wakeSupervisor();
}

void WasapiEngine::setDryWetPercent(const float percent) noexcept
{
    dryWetPercent_.store(std::clamp(percent, 0.0f, 100.0f), std::memory_order_relaxed);
}

void WasapiEngine::setOutputGainDb(const float gainDb) noexcept
{
    outputGainDb_.store(std::clamp(gainDb, -18.0f, 12.0f), std::memory_order_relaxed);
}

bool WasapiEngine::consumeDeviceListChanged() noexcept
{
    return deviceListChanged_.exchange(false, std::memory_order_acq_rel);
}

AudioTelemetry WasapiEngine::telemetry()
{
    AudioTelemetry t;
    t.inputPeak = inputPeak_.exchange(0.0f, std::memory_order_relaxed);
    t.outputPeak = outputPeak_.exchange(0.0f, std::memory_order_relaxed);
    t.sampleRate = activeSampleRate_.load(std::memory_order_relaxed);
    t.captureChannels = captureChannels_.load(std::memory_order_relaxed);
    t.renderChannels = renderChannels_.load(std::memory_order_relaxed);
    t.captureBufferFrames = captureBufferFrames_.load(std::memory_order_relaxed);
    t.renderBufferFrames = renderBufferFrames_.load(std::memory_order_relaxed);
    t.active = streamsActive_.load(std::memory_order_acquire);
    t.loopbackWarning = loopbackWarning_.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        t.statusText = statusText_;
    }
    return t;
}

float WasapiEngine::softLimit(float sample) noexcept
{
    if (!std::isfinite(sample))
        return 0.0f;
    constexpr float knee = 0.95f;
    if (sample > knee)
        return knee + (1.0f - knee) * std::tanh((sample - knee) * 20.0f);
    if (sample < -knee)
        return -knee + (1.0f - knee) * std::tanh((sample + knee) * 20.0f);
    return sample;
}

std::size_t WasapiEngine::trimPassthroughRing(rvc::SpscFloatRing& ring,
                                              const std::size_t framesNeeded,
                                              const std::size_t targetFill,
                                              const std::size_t maxFill) noexcept
{
    const std::size_t avail = ring.readable();
    if (avail > maxFill + framesNeeded) {
        const std::size_t keep = targetFill + framesNeeded;
        if (avail > keep)
            return ring.discard(avail - keep);
    }
    return 0;
}

void WasapiEngine::setAudioStatus(const bool active, const std::wstring& text, const bool loopbackWarn)
{
    streamsActive_.store(active, std::memory_order_release);
    loopbackWarning_.store(loopbackWarn, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(statusMutex_);
    statusText_ = text;
}

bool WasapiEngine::openStreams(ActiveStream& stream, std::wstring& errorOut)
{
    std::wstring inId, inHint, outId, outHint;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        inId = inputDeviceId_;
        inHint = inputDeviceNameHint_;
        outId = outputDeviceId_;
        outHint = outputDeviceNameHint_;
    }

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put()));
    if (FAILED(hr) || !enumerator) {
        errorOut = L"WASAPI enumerator failed (" + formatHresult(hr) + L")";
        return false;
    }

    ComPtr<IMMDevice> inDev;
    ComPtr<IMMDevice> outDev;
    if (!resolveEndpoint(enumerator.get(), eCapture, inId, inHint, inDev, stream.inputName)) {
        errorOut = L"Selected input device is unavailable";
        return false;
    }
    if (!resolveEndpoint(enumerator.get(), eRender, outId, outHint, outDev, stream.outputName)) {
        errorOut = L"Selected output device is unavailable";
        return false;
    }

    stream.captureEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    stream.renderEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    stream.stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stream.captureEvent || !stream.renderEvent || !stream.stopEvent) {
        errorOut = L"Failed to create audio sync events";
        return false;
    }

    uint32_t captureSr = kPreferredSampleRate;
    uint32_t renderSr = kPreferredSampleRate;
    if (!initAudioClient(inDev.get(), kPreferredSampleRate, stream.captureEvent,
                         stream.captureClient, captureSr, stream.captureChannels,
                         stream.captureBufferFrames, hr)) {
        errorOut = L"Input open failed (" + formatHresult(hr) + L")";
        return false;
    }
    if (!initAudioClient(outDev.get(), captureSr, stream.renderEvent,
                         stream.renderClient, renderSr, stream.renderChannels,
                         stream.renderBufferFrames, hr)) {
        errorOut = L"Output open failed (" + formatHresult(hr) + L")";
        return false;
    }
    if (captureSr != renderSr) {
        errorOut = L"Input/Output sample rate mismatch (" + std::to_wstring(captureSr)
            + L" vs " + std::to_wstring(renderSr) + L" Hz)";
        return false;
    }
    stream.sampleRate = captureSr;

    hr = stream.captureClient->GetService(__uuidof(IAudioCaptureClient),
                                          reinterpret_cast<void**>(stream.captureService.put()));
    if (FAILED(hr) || !stream.captureService) {
        errorOut = L"Capture service failed (" + formatHresult(hr) + L")";
        return false;
    }
    hr = stream.renderClient->GetService(__uuidof(IAudioRenderClient),
                                         reinterpret_cast<void**>(stream.renderService.put()));
    if (FAILED(hr) || !stream.renderService) {
        errorOut = L"Render service failed (" + formatHresult(hr) + L")";
        return false;
    }

    // Prime the render buffer with silence before Start() so event callbacks begin smoothly.
    BYTE* primeData = nullptr;
    if (SUCCEEDED(stream.renderService->GetBuffer(stream.renderBufferFrames, &primeData))) {
        stream.renderService->ReleaseBuffer(stream.renderBufferFrames, AUDCLNT_BUFFERFLAGS_SILENT);
    }

    passthroughRing_.resetUnsafe();
    worker_.setSampleRate(static_cast<double>(stream.sampleRate));

    activeSampleRate_.store(stream.sampleRate, std::memory_order_relaxed);
    captureChannels_.store(stream.captureChannels, std::memory_order_relaxed);
    renderChannels_.store(stream.renderChannels, std::memory_order_relaxed);
    captureBufferFrames_.store(stream.captureBufferFrames, std::memory_order_relaxed);
    renderBufferFrames_.store(stream.renderBufferFrames, std::memory_order_relaxed);

    hr = stream.captureClient->Start();
    if (FAILED(hr)) {
        errorOut = L"Input Start() failed (" + formatHresult(hr) + L")";
        return false;
    }
    hr = stream.renderClient->Start();
    if (FAILED(hr)) {
        stream.captureClient->Stop();
        errorOut = L"Output Start() failed (" + formatHresult(hr) + L")";
        return false;
    }

    stream.open = true;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        activeInputId_ = getDeviceId(inDev.get());
        activeOutputId_ = getDeviceId(outDev.get());
    }
    stream.captureThread = std::thread(&WasapiEngine::captureThreadMain, this, &stream);
    stream.renderThread = std::thread(&WasapiEngine::renderThreadMain, this, &stream);

    const std::wstring inLower = toLower(stream.inputName);
    const std::wstring outLower = toLower(stream.outputName);
    const bool loopback = inLower.find(L"cable output") != std::wstring::npos
        && outLower.find(L"cable input") != std::wstring::npos;

    const std::wstring srText = (stream.sampleRate % 1000 == 0)
        ? std::to_wstring(stream.sampleRate / 1000)
        : (std::to_wstring(stream.sampleRate / 1000) + L"." + std::to_wstring((stream.sampleRate % 1000) / 100));
    std::wstring summary = L"WASAPI " + srText + L" kHz · "
        + std::to_wstring(stream.captureBufferFrames) + L"/" + std::to_wstring(stream.renderBufferFrames) + L"f";
    if (loopback)
        summary = L"Warning: CABLE Output -> CABLE Input feedback loop!";
    setAudioStatus(true, summary, loopback);
    return true;
}

void WasapiEngine::closeStreams(ActiveStream& stream)
{
    if (stream.stopEvent)
        SetEvent(stream.stopEvent);
    if (stream.captureThread.joinable())
        stream.captureThread.join();
    if (stream.renderThread.joinable())
        stream.renderThread.join();
    if (stream.captureClient)
        stream.captureClient->Stop();
    if (stream.renderClient)
        stream.renderClient->Stop();

    stream.captureService.reset();
    stream.renderService.reset();
    stream.captureClient.reset();
    stream.renderClient.reset();
    if (stream.captureEvent) { CloseHandle(stream.captureEvent); stream.captureEvent = nullptr; }
    if (stream.renderEvent) { CloseHandle(stream.renderEvent); stream.renderEvent = nullptr; }
    if (stream.stopEvent) { CloseHandle(stream.stopEvent); stream.stopEvent = nullptr; }
    stream.open = false;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        activeInputId_.clear();
        activeOutputId_.clear();
    }
    streamsActive_.store(false, std::memory_order_release);
    inputPeak_.store(0.0f, std::memory_order_relaxed);
    outputPeak_.store(0.0f, std::memory_order_relaxed);
}

void WasapiEngine::captureThreadMain(ActiveStream* const stream)
{
    ScopedComInit com(COINIT_MULTITHREADED);
    DWORD taskIdx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);

    std::vector<float> mono(16384, 0.0f);
    HANDLE waitHandles[2] = {stream->stopEvent, stream->captureEvent};
    const uint32_t channels = std::max<uint32_t>(1, stream->captureChannels);

    while (true) {
        const DWORD wait = WaitForMultipleObjects(2, waitHandles, FALSE, 500);
        if (wait == WAIT_OBJECT_0)
            break;
        if (wait != WAIT_OBJECT_0 + 1 && wait != WAIT_TIMEOUT)
            break;

        UINT32 packetFrames = 0;
        HRESULT hr = stream->captureService->GetNextPacketSize(&packetFrames);
        if (FAILED(hr)) {
            requestReconnect();
            break;
        }

        while (packetFrames > 0) {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD flags = 0;
            hr = stream->captureService->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
            if (FAILED(hr)) {
                requestReconnect();
                goto exit_capture;
            }

            const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr;
            const auto* floatData = reinterpret_cast<const float*>(data);
            UINT32 offset = 0;
            float peak = 0.0f;

            while (offset < numFrames) {
                const UINT32 chunk = std::min<UINT32>(numFrames - offset, static_cast<UINT32>(mono.size()));
                if (silent) {
                    std::memset(mono.data(), 0, static_cast<std::size_t>(chunk) * sizeof(float));
                } else if (channels == 1) {
                    for (UINT32 i = 0; i < chunk; ++i) {
                        float s = floatData[offset + i];
                        if (!std::isfinite(s)) s = 0.0f;
                        mono[i] = s;
                        peak = std::max(peak, std::abs(s));
                    }
                } else {
                    for (UINT32 i = 0; i < chunk; ++i) {
                        const std::size_t base = static_cast<std::size_t>(offset + i) * channels;
                        float l = floatData[base];
                        float r = floatData[base + 1];
                        if (!std::isfinite(l)) l = 0.0f;
                        if (!std::isfinite(r)) r = 0.0f;
                        const float s = 0.5f * (l + r);
                        mono[i] = s;
                        peak = std::max(peak, std::abs(s));
                    }
                }

                passthroughRing_.push(mono.data(), chunk);
                if (engineRequested_.load(std::memory_order_relaxed) && worker_.isReady())
                    worker_.pushInput(mono.data(), chunk);

                offset += chunk;
            }

            updateAtomicMax(inputPeak_, peak);
            stream->captureService->ReleaseBuffer(numFrames);

            hr = stream->captureService->GetNextPacketSize(&packetFrames);
            if (FAILED(hr)) {
                requestReconnect();
                goto exit_capture;
            }
        }
    }

exit_capture:
    if (mmcss)
        AvRevertMmThreadCharacteristics(mmcss);
}

void WasapiEngine::renderThreadMain(ActiveStream* const stream)
{
    ScopedComInit com(COINIT_MULTITHREADED);
    DWORD taskIdx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);

    const uint32_t sampleRate = std::max<uint32_t>(8000, stream->sampleRate);
    const uint32_t channels = std::max<uint32_t>(1, stream->renderChannels);
    const std::size_t targetJitter = sampleRate / 50; // 20 ms
    const std::size_t maxJitter = sampleRate / 20;    // 50 ms
    const std::size_t maxDelay = static_cast<std::size_t>(sampleRate) * 4;

    std::vector<float> dry(16384, 0.0f);
    std::vector<float> wet(16384, 0.0f);
    std::vector<float> outMono(16384, 0.0f);
    std::vector<float> dryDelay(maxDelay, 0.0f);
    std::size_t dryWritePos = 0;
    float activeBlend = 0.0f;
    float lastDry = 0.0f;
    float lastWet = 0.0f;
    float lastWetRendered = 0.0f;
    bool dryPrimed = false;

    HANDLE waitHandles[2] = {stream->stopEvent, stream->renderEvent};

    while (true) {
        const DWORD wait = WaitForMultipleObjects(2, waitHandles, FALSE, 500);
        if (wait == WAIT_OBJECT_0)
            break;
        if (wait != WAIT_OBJECT_0 + 1 && wait != WAIT_TIMEOUT)
            break;

        UINT32 padding = 0;
        HRESULT hr = stream->renderClient->GetCurrentPadding(&padding);
        if (FAILED(hr)) {
            requestReconnect();
            break;
        }

        const UINT32 availableFrames = stream->renderBufferFrames > padding
            ? stream->renderBufferFrames - padding : 0;
        if (availableFrames == 0)
            continue;

        BYTE* rawOut = nullptr;
        hr = stream->renderService->GetBuffer(availableFrames, &rawOut);
        if (FAILED(hr) || !rawOut) {
            requestReconnect();
            break;
        }

        auto* floatOut = reinterpret_cast<float*>(rawOut);
        UINT32 offset = 0;
        float peak = 0.0f;

        const bool requested = engineRequested_.load(std::memory_order_relaxed);
        const bool wetReady = requested && worker_.isReady();
        const bool passthroughOff = offPassthrough_.load(std::memory_order_relaxed);
        const float mix = dryWetPercent_.load(std::memory_order_relaxed) / 100.0f;
        const float gain = std::pow(10.0f, outputGainDb_.load(std::memory_order_relaxed) / 20.0f);
        const std::size_t delayFrames = std::min<std::size_t>(
            worker_.latencyFrames(), maxDelay > 1 ? maxDelay - 1 : 0);

        while (offset < availableFrames) {
            const UINT32 n = std::min<UINT32>(availableFrames - offset, static_cast<UINT32>(outMono.size()));

            trimPassthroughRing(passthroughRing_, n, targetJitter, maxJitter);
            std::size_t dryRead = 0;
            if (!dryPrimed) {
                if (passthroughRing_.readable() >= targetJitter)
                    dryPrimed = true;
            }
            if (dryPrimed) {
                dryRead = passthroughRing_.pop(dry.data(), n);
                if (dryRead < n)
                    dryPrimed = false; // Re-prime jitter buffer cleanly after an underrun
            }
            if (dryRead < n) {
                const float tailStart = dryRead > 0 ? dry[dryRead - 1] : lastDry;
                for (std::size_t i = dryRead; i < n; ++i) {
                    const std::size_t k = i - dryRead;
                    dry[i] = k < 32 ? tailStart * (1.0f - static_cast<float>(k + 1) / 32.0f) : 0.0f;
                }
            }
            lastDry = dry[n - 1];

            if (!wetReady) {
                for (UINT32 i = 0; i < n; ++i) {
                    dryDelay[(dryWritePos + i) % maxDelay] = dry[i];
                    const float offSample = passthroughOff ? dry[i] : 0.0f;
                    // Smooth 32-sample decay from the exact last rendered wet amplitude to prevent clicks.
                    const float fade = (i < 32 && lastWetRendered != 0.0f)
                        ? (1.0f - static_cast<float>(i + 1) / 32.0f)
                        : 0.0f;
                    activeBlend = std::max(0.0f, activeBlend - 1.0f / 1024.0f);
                    const float s = softLimit(offSample * (1.0f - fade) + lastWetRendered * fade);
                    outMono[i] = s;
                    peak = std::max(peak, std::abs(s));
                }
                lastWet = 0.0f;
                lastWetRendered = 0.0f;
            } else {
                const std::size_t wetRead = worker_.popOutput(wet.data(), n);
                if (wetRead < n) {
                    const float tailStart = wetRead > 0 ? wet[wetRead - 1] : lastWet;
                    for (std::size_t i = wetRead; i < n; ++i) {
                        const std::size_t k = i - wetRead;
                        wet[i] = k < 32 ? tailStart * (1.0f - static_cast<float>(k + 1) / 32.0f) : 0.0f;
                    }
                }
                lastWet = wet[n - 1];

                const std::size_t readBase = (dryWritePos + maxDelay - delayFrames) % maxDelay;
                for (UINT32 i = 0; i < n; ++i) {
                    dryDelay[(dryWritePos + i) % maxDelay] = dry[i];
                    const float dryAligned = dryDelay[(readBase + i) % maxDelay];
                    const float wetScaled = wet[i] * gain;
                    const float processed = dryAligned * (1.0f - mix) + wetScaled * mix;
                    const float offSample = passthroughOff ? dry[i] : 0.0f;
                    activeBlend = std::min(1.0f, activeBlend + 1.0f / 2048.0f);
                    const float blended = offSample * (1.0f - activeBlend) + processed * activeBlend;
                    const float s = softLimit(blended);
                    outMono[i] = s;
                    peak = std::max(peak, std::abs(s));
                }
                lastWetRendered = outMono[n - 1];
            }
            dryWritePos = (dryWritePos + n) % maxDelay;

            for (UINT32 i = 0; i < n; ++i) {
                const std::size_t base = static_cast<std::size_t>(offset + i) * channels;
                const float s = outMono[i];
                for (uint32_t c = 0; c < channels; ++c)
                    floatOut[base + c] = s;
            }
            offset += n;
        }

        updateAtomicMax(outputPeak_, peak);
        hr = stream->renderService->ReleaseBuffer(availableFrames, 0);
        if (FAILED(hr)) {
            requestReconnect();
            break;
        }
    }

    if (mmcss)
        AvRevertMmThreadCharacteristics(mmcss);
}

void WasapiEngine::supervisorMain()
{
    ScopedComInit com(COINIT_MULTITHREADED);

    ComPtr<IMMDeviceEnumerator> enumerator;
    NotificationClient* notifier = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put())))) {
        notifier = new NotificationClient(*this);
        enumerator->RegisterEndpointNotificationCallback(notifier);
    }

    ActiveStream stream;
    auto nextRetry = std::chrono::steady_clock::now();

    auto waitWake = [this](DWORD timeoutMs) {
        if (supervisorWakeEvent_)
            WaitForSingleObject(static_cast<HANDLE>(supervisorWakeEvent_), timeoutMs);
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
    };

    while (!stopSupervisor_.load(std::memory_order_acquire)) {
        const bool needAudio = engineRequested_.load(std::memory_order_acquire)
            || offPassthrough_.load(std::memory_order_acquire);

        if (!needAudio) {
            if (stream.open)
                closeStreams(stream);
            setAudioStatus(false, L"Audio standby (mic released)");
            reconnectRequested_.store(false, std::memory_order_release);
            waitWake(500);
            continue;
        }

        const bool reconnect = reconnectRequested_.exchange(false, std::memory_order_acq_rel);
        if (reconnect && stream.open)
            closeStreams(stream);

        DWORD waitMs = 500;
        if (!stream.open) {
            const auto now = std::chrono::steady_clock::now();
            if (reconnect || now >= nextRetry) {
                std::wstring error;
                if (!openStreams(stream, error)) {
                    closeStreams(stream);
                    setAudioStatus(false, error);
                    nextRetry = now + std::chrono::milliseconds(1500);
                    waitMs = 1500;
                }
            } else {
                const auto remain = std::chrono::duration_cast<std::chrono::milliseconds>(nextRetry - now).count();
                waitMs = static_cast<DWORD>(std::clamp<long long>(remain, 50, 1500));
            }
        }

        waitWake(waitMs);
    }

    if (stream.open)
        closeStreams(stream);

    if (enumerator && notifier) {
        enumerator->UnregisterEndpointNotificationCallback(notifier);
        notifier->Release();
    }
}

} // namespace gs
