#pragma once

#include "core/SpscRing.hpp"
#include "core/WorkerClient.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace gs {

struct AudioDeviceInfo {
    std::wstring id;       // Empty means Windows default endpoint
    std::wstring name;
    bool isDefault = false;
};

struct AudioTelemetry {
    float inputPeak = 0.0f;
    float outputPeak = 0.0f;
    uint32_t sampleRate = 48000;
    uint32_t captureChannels = 0;
    uint32_t renderChannels = 0;
    uint32_t captureBufferFrames = 0;
    uint32_t renderBufferFrames = 0;
    bool active = false;
    bool loopbackWarning = false;
    std::wstring statusText;
};

class WasapiEngine {
public:
    explicit WasapiEngine(rvc::WorkerClient& worker);
    ~WasapiEngine();

    WasapiEngine(const WasapiEngine&) = delete;
    WasapiEngine& operator=(const WasapiEngine&) = delete;

    static std::vector<AudioDeviceInfo> enumerateInputDevices();
    static std::vector<AudioDeviceInfo> enumerateOutputDevices();

    void start();
    void stop();

    void setDevices(const std::wstring& inputId, const std::wstring& inputNameHint,
                    const std::wstring& outputId, const std::wstring& outputNameHint);
    void requestReconnect();

    void setEngineRequested(bool requested) noexcept;
    void setOffPassthrough(bool passthrough) noexcept;
    void setDryWetPercent(float percent) noexcept;
    void setOutputGainDb(float gainDb) noexcept;

    bool consumeDeviceListChanged() noexcept;
    AudioTelemetry telemetry();

    // Pure helper exposed for unit testing drift clamping and soft limiter.
    static float softLimit(float sample) noexcept;
    static std::size_t trimPassthroughRing(rvc::SpscFloatRing& ring,
                                           std::size_t framesNeeded,
                                           std::size_t targetFill,
                                           std::size_t maxFill) noexcept;

private:
    class NotificationClient;

    struct ActiveStream;

    void supervisorMain();
    bool openStreams(ActiveStream& stream, std::wstring& errorOut);
    void closeStreams(ActiveStream& stream);
    void captureThreadMain(ActiveStream* stream);
    void renderThreadMain(ActiveStream* stream);
    void setAudioStatus(bool active, const std::wstring& text, bool loopbackWarn = false);
    void wakeSupervisor() noexcept;

    rvc::WorkerClient& worker_;

    std::atomic<bool> stopSupervisor_ {false};
    std::atomic<bool> engineRequested_ {false};
    std::atomic<bool> offPassthrough_ {true};
    std::atomic<float> dryWetPercent_ {100.0f};
    std::atomic<float> outputGainDb_ {12.0f};
    std::atomic<bool> reconnectRequested_ {true};
    std::atomic<bool> deviceListChanged_ {false};

    std::atomic<float> inputPeak_ {0.0f};
    std::atomic<float> outputPeak_ {0.0f};
    std::atomic<uint32_t> activeSampleRate_ {48000};
    std::atomic<uint32_t> captureChannels_ {0};
    std::atomic<uint32_t> renderChannels_ {0};
    std::atomic<uint32_t> captureBufferFrames_ {0};
    std::atomic<uint32_t> renderBufferFrames_ {0};
    std::atomic<bool> streamsActive_ {false};
    std::atomic<bool> loopbackWarning_ {false};

    mutable std::mutex configMutex_;
    std::wstring inputDeviceId_;
    std::wstring inputDeviceNameHint_;
    std::wstring outputDeviceId_;
    std::wstring outputDeviceNameHint_;
    std::wstring activeInputId_;
    std::wstring activeOutputId_;

    mutable std::mutex statusMutex_;
    std::wstring statusText_ {L"Audio idle"};

    void* supervisorWakeEvent_ = nullptr; // HANDLE
    rvc::SpscFloatRing passthroughRing_ {65536, false};
    std::thread supervisorThread_;
};

} // namespace gs
