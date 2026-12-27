#pragma once

#include <climits>
#include <string>

namespace gs {

inline constexpr int kUnsetWindowPos = INT_MIN;

struct AppSettings {
    // Paths (UTF-8 for WorkerClient compatibility)
    std::string rvcRoot;
    std::string pythonPath;
    std::string modelPath;
    std::string indexPath;

    // Audio devices (UTF-16 for Win32/WASAPI)
    std::wstring inputDeviceId;
    std::wstring inputDeviceName;
    std::wstring outputDeviceId;
    std::wstring outputDeviceName;

    // Behavior
    bool offPassthrough = true;
    bool autoStartEngine = false;
    bool minimizeToTray = true;
    bool startAtLogin = false;

    // RVC Parameters (defaulting to current RVCRealtime profile values)
    double pitch = 12.0;          // -24 .. 24 st (int)
    double formant = 0.0;         // -12 .. 12 st
    double indexRate = 0.0;       // 0 .. 1
    double rmsMix = 0.0;          // 0 .. 1
    double threshold = -60.0;     // -60 .. 0 dB
    double blockMs = 200.0;       // 20 .. 1000 ms (int)
    double crossfadeMs = 90.0;    // 10 .. 100 ms (int)
    double contextMs = 2500.0;    // 500 .. 3000 ms (int)
    int f0Method = 0;             // 0=RMVPE, 1=FCPE, 2=PM
    double mix = 100.0;           // 0 .. 100 %
    double outputGain = 12.0;     // -18 .. 12 dB
    bool gpuPriority = true;
    double maxLatencyMs = 500.0;  // 100 .. 2000 ms (int)

    // Window position (kUnsetWindowPos means default OS placement)
    int windowX = kUnsetWindowPos;
    int windowY = kUnsetWindowPos;
};

std::wstring defaultSettingsFilePath(bool createDirectory = false);

// Load settings from the specified INI file. If the file does not exist and
// allowMigration is true, imports initial defaults from %LOCALAPPDATA%\RVCRealtime\settings.ini
// and %USERPROFILE%\.KoordASIO.toml when present.
bool loadSettings(AppSettings& settings, const std::wstring& path = {}, bool allowMigration = true);
bool saveSettings(const AppSettings& settings, const std::wstring& path = {});

bool isStartAtLoginEnabled();
bool setStartAtLoginEnabled(bool enabled);

std::wstring utf8ToWide(const std::string& text);
std::string wideToUtf8(const std::wstring& text);
bool pathIsFile(const std::string& utf8Path);
bool pathIsDirectory(const std::string& utf8Path);
bool is64BitExecutable(const std::string& utf8Path);
std::string validateRvcPaths(const AppSettings& settings);

} // namespace gs
