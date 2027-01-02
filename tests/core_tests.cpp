#include "audio/WasapiEngine.hpp"
#include "core/RealtimePolicy.hpp"
#include "core/Settings.hpp"
#include "core/SpscRing.hpp"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const char* expr, int line)
{
    if (!cond) {
        std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
        ++gFailures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

void testRingAndRealtimePolicy()
{
    rvc::SpscFloatRing ring(64, true);
    std::vector<float> a(32, 0.25f);
    std::vector<float> b(32, 0.75f);
    CHECK(ring.push(a.data(), a.size(), nullptr, 10.0) == 32);
    CHECK(ring.push(b.data(), b.size(), nullptr, 10.5) == 32);
    CHECK(ring.readable() == 64);

    // Cutoff at 10.2 should expire the first 32 samples and keep the second 32.
    const std::size_t trimmed = rvc::trimStaleAudio(ring, 32, 10.2);
    CHECK(trimmed == 32);
    CHECK(ring.readable() == 32);
    CHECK(std::abs(ring.oldestTimestamp() - 10.5) < 1e-6);

    std::vector<float> out(32, 0.0f);
    CHECK(ring.pop(out.data(), 32) == 32);
    CHECK(std::abs(out[0] - 0.75f) < 1e-6f);

    // Discard-before boundary must preserve samples written after the boundary.
    CHECK(ring.push(a.data(), 16, nullptr, 11.0) == 16);
    const std::size_t boundary = ring.writePosition();
    CHECK(ring.push(b.data(), 16, nullptr, 11.2) == 16);
    CHECK(ring.discardBefore(boundary) == 16);
    CHECK(ring.readable() == 16);
    CHECK(ring.pop(out.data(), 16) == 16);
    CHECK(std::abs(out[0] - 0.75f) < 1e-6f);

    // Synthetic startup silence (timestamp 0.0) must never be expired by latency-budget cutoff.
    CHECK(ring.pushZeros(24, 0.0) == 24);
    CHECK(ring.discardExpired(999999.0) == 0);
    CHECK(ring.readable() == 24);
    CHECK(ring.oldestTimestamp() == 0.0);
    CHECK(ring.discard(24) == 24);
}

void testAudioHelpersAndEnumeration()
{
    // Soft limiter must stay transparent below knee and stay strictly within [-1, 1] above.
    CHECK(std::abs(gs::WasapiEngine::softLimit(0.5f) - 0.5f) < 1e-6f);
    CHECK(std::abs(gs::WasapiEngine::softLimit(-0.8f) + 0.8f) < 1e-6f);
    CHECK(gs::WasapiEngine::softLimit(5.0f) > 0.95f && gs::WasapiEngine::softLimit(5.0f) <= 1.0f);
    CHECK(gs::WasapiEngine::softLimit(-5.0f) < -0.95f && gs::WasapiEngine::softLimit(-5.0f) >= -1.0f);
    CHECK(gs::WasapiEngine::softLimit(std::numeric_limits<float>::quiet_NaN()) == 0.0f);

    // Passthrough drift clamp must cap queued samples down to targetFill + framesNeeded.
    rvc::SpscFloatRing pRing(4096, false);
    std::vector<float> block(3000, 0.1f);
    CHECK(pRing.push(block.data(), block.size()) == 3000);
    const std::size_t dropped = gs::WasapiEngine::trimPassthroughRing(pRing, 480, 960, 2400);
    CHECK(dropped == 3000 - (960 + 480));
    CHECK(pRing.readable() == 960 + 480);

    // Real WASAPI endpoint enumeration must succeed and at least return the System Default entries.
    const auto inputs = gs::WasapiEngine::enumerateInputDevices();
    const auto outputs = gs::WasapiEngine::enumerateOutputDevices();
    CHECK(!inputs.empty());
    CHECK(!outputs.empty());
    CHECK(inputs[0].id.empty());
    CHECK(outputs[0].id.empty());
    std::cout << "Enumerated " << (inputs.size() - 1) << " input device(s) and "
              << (outputs.size() - 1) << " output device(s).\n";
}

void testSettingsRoundTrip()
{
    // Verify built-in defaults match current RVCRealtime settings and auto-start is off.
    {
        gs::AppSettings defaults;
        CHECK(!defaults.autoStartEngine);
        CHECK(defaults.offPassthrough);
        CHECK(defaults.minimizeToTray);
        CHECK(defaults.gpuPriority);
        CHECK(std::abs(defaults.pitch - 12.0) < 1e-6);
        CHECK(std::abs(defaults.formant - 0.0) < 1e-6);
        CHECK(std::abs(defaults.indexRate - 0.0) < 1e-6);
        CHECK(std::abs(defaults.rmsMix - 0.0) < 1e-6);
        CHECK(std::abs(defaults.threshold + 60.0) < 1e-6);
        CHECK(std::abs(defaults.blockMs - 200.0) < 1e-6);
        CHECK(std::abs(defaults.crossfadeMs - 90.0) < 1e-6);
        CHECK(std::abs(defaults.contextMs - 2500.0) < 1e-6);
        CHECK(defaults.f0Method == 0);
        CHECK(std::abs(defaults.mix - 100.0) < 1e-6);
        CHECK(std::abs(defaults.outputGain - 12.0) < 1e-6);
        CHECK(std::abs(defaults.maxLatencyMs - 500.0) < 1e-6);
    }

    const auto tempDir = std::filesystem::temp_directory_path() / L"gs_rvc_test_settings";
    std::filesystem::create_directories(tempDir);
    const std::wstring iniPath = (tempDir / L"test_settings.ini").wstring();
    std::filesystem::remove(iniPath);

    gs::AppSettings written;
    written.rvcRoot = "C:\\RVC\\package";
    written.pythonPath = "C:\\RVC\\package\\runtime\\python.exe";
    written.modelPath = "C:\\RVC\\models\\\xE5\x88\x9D\xE9\x9F\xB3\xE3\x83\x9F\xE3\x82\xAF_\xE6\xB5\x8B\xE8\xAF\x95_caf\xC3\xA9.pth";
    written.indexPath = "C:\\RVC\\models\\voice.index";
    written.inputDeviceId = L"{0.0.1.00000000}.{11111111-2222-3333-4444-555555555555}";
    written.inputDeviceName = L"麦克风 (USB Condenser Microphone)";
    written.outputDeviceId = L"{0.0.0.00000000}.{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}";
    written.outputDeviceName = L"CABLE Input (VB-Audio Virtual Cable)";
    written.offPassthrough = false;
    written.autoStartEngine = true;
    written.minimizeToTray = false;
    written.pitch = 12.0;
    written.formant = -0.35;
    written.indexRate = 0.255;
    written.rmsMix = 0.125;
    written.threshold = -42.5;
    written.blockMs = 200.0;
    written.crossfadeMs = 90.0;
    written.contextMs = 2500.0;
    written.f0Method = 1;
    written.mix = 87.5;
    written.outputGain = 11.5;
    written.gpuPriority = false;
    written.maxLatencyMs = 500.0;
    written.windowX = 320;
    written.windowY = 180;

    CHECK(gs::saveSettings(written, iniPath));

    gs::AppSettings loaded;
    CHECK(gs::loadSettings(loaded, iniPath, false));
    CHECK(loaded.rvcRoot == written.rvcRoot);
    CHECK(loaded.pythonPath == written.pythonPath);
    CHECK(loaded.modelPath == written.modelPath);
    CHECK(loaded.indexPath == written.indexPath);
    CHECK(loaded.inputDeviceId == written.inputDeviceId);
    CHECK(loaded.inputDeviceName == written.inputDeviceName);
    CHECK(loaded.outputDeviceId == written.outputDeviceId);
    CHECK(loaded.outputDeviceName == written.outputDeviceName);
    CHECK(loaded.offPassthrough == written.offPassthrough);
    CHECK(loaded.autoStartEngine == written.autoStartEngine);
    CHECK(loaded.minimizeToTray == written.minimizeToTray);
    CHECK(std::abs(loaded.pitch - written.pitch) < 1e-6);
    CHECK(std::abs(loaded.formant - written.formant) < 1e-6);
    CHECK(std::abs(loaded.indexRate - written.indexRate) < 1e-6);
    CHECK(std::abs(loaded.rmsMix - written.rmsMix) < 1e-6);
    CHECK(std::abs(loaded.threshold - written.threshold) < 1e-6);
    CHECK(std::abs(loaded.blockMs - written.blockMs) < 1e-6);
    CHECK(std::abs(loaded.crossfadeMs - written.crossfadeMs) < 1e-6);
    CHECK(std::abs(loaded.contextMs - written.contextMs) < 1e-6);
    CHECK(loaded.f0Method == written.f0Method);
    CHECK(std::abs(loaded.mix - written.mix) < 1e-6);
    CHECK(std::abs(loaded.outputGain - written.outputGain) < 1e-6);
    CHECK(loaded.gpuPriority == written.gpuPriority);
    CHECK(std::abs(loaded.maxLatencyMs - written.maxLatencyMs) < 1e-6);
    CHECK(loaded.windowX == written.windowX);
    CHECK(loaded.windowY == written.windowY);

    std::filesystem::remove_all(tempDir);
}

} // namespace

int main()
{
    testRingAndRealtimePolicy();
    testAudioHelpersAndEnumeration();
    testSettingsRoundTrip();
    if (gFailures == 0) {
        std::cout << "All GS RVC Realtime core tests passed.\n";
        return 0;
    }
    std::cerr << gFailures << " test failure(s).\n";
    return 1;
}
