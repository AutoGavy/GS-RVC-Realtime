#include "core/Settings.hpp"
#include "core/RealtimePolicy.hpp"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <vector>

namespace gs {
namespace {

constexpr const wchar_t* kRunRegPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunRegValue = L"GS RVC Realtime";

std::wstring getLocalAppDataDir()
{
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)) && raw) {
        std::wstring result(raw);
        CoTaskMemFree(raw);
        return result;
    }
    wchar_t buf[MAX_PATH] {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH) > 0)
        return buf;
    return L".";
}

std::wstring getUserProfileDir()
{
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &raw)) && raw) {
        std::wstring result(raw);
        CoTaskMemFree(raw);
        return result;
    }
    wchar_t buf[MAX_PATH] {};
    if (GetEnvironmentVariableW(L"USERPROFILE", buf, MAX_PATH) > 0)
        return buf;
    return {};
}

bool wideFileExists(const std::wstring& path)
{
    if (path.empty())
        return false;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring readIniWide(const std::wstring& file, const wchar_t* section, const wchar_t* key, const wchar_t* fallback = L"")
{
    std::vector<wchar_t> buf(32768, L'\0');
    GetPrivateProfileStringW(section, key, fallback, buf.data(), static_cast<DWORD>(buf.size()), file.c_str());
    return std::wstring(buf.data());
}

bool writeIniWide(const std::wstring& file, const wchar_t* section, const wchar_t* key, const std::wstring& value)
{
    return WritePrivateProfileStringW(section, key, value.c_str(), file.c_str()) != FALSE;
}

bool parseDouble(const std::string& text, double& out)
{
    if (text.empty())
        return false;
    double value = 0.0;
    const auto res = std::from_chars(text.data(), text.data() + text.size(), value);
    if (res.ec != std::errc{} || res.ptr != text.data() + text.size() || !std::isfinite(value))
        return false;
    out = value;
    return true;
}

std::wstring formatDouble(const double value)
{
    char buf[64] {};
    const auto res = std::to_chars(buf, buf + sizeof(buf) - 1, value,
                                   std::chars_format::general, std::numeric_limits<double>::max_digits10);
    if (res.ec != std::errc{})
        return L"0";
    return utf8ToWide(std::string(buf, res.ptr));
}

void readBoundedDouble(const std::wstring& file, const wchar_t* section, const wchar_t* key,
                       double& target, const double minVal, const double maxVal)
{
    const std::string text = wideToUtf8(readIniWide(file, section, key));
    double v = 0.0;
    if (parseDouble(text, v) && v >= minVal && v <= maxVal)
        target = v;
}

void readBool(const std::wstring& file, const wchar_t* section, const wchar_t* key, bool& target)
{
    const std::string text = wideToUtf8(readIniWide(file, section, key));
    double v = 0.0;
    if (parseDouble(text, v))
        target = v >= 0.5;
}

void readParametersFromIni(const std::wstring& file, AppSettings& s)
{
    const std::string root = wideToUtf8(readIniWide(file, L"Paths", L"RvcRoot"));
    const std::string py = wideToUtf8(readIniWide(file, L"Paths", L"PythonPath"));
    const std::string model = wideToUtf8(readIniWide(file, L"Paths", L"ModelPath"));
    const std::string index = wideToUtf8(readIniWide(file, L"Paths", L"IndexPath"));
    if (!root.empty()) s.rvcRoot = root;
    if (!py.empty()) s.pythonPath = py;
    if (!model.empty()) s.modelPath = model;
    if (!index.empty()) s.indexPath = index;

    readBoundedDouble(file, L"Parameters", L"Pitch", s.pitch, -24.0, 24.0);
    readBoundedDouble(file, L"Parameters", L"Formant", s.formant, -12.0, 12.0);
    readBoundedDouble(file, L"Parameters", L"IndexRate", s.indexRate, 0.0, 1.0);
    readBoundedDouble(file, L"Parameters", L"RmsMix", s.rmsMix, 0.0, 1.0);
    readBoundedDouble(file, L"Parameters", L"Threshold", s.threshold, -60.0, 0.0);
    readBoundedDouble(file, L"Parameters", L"BlockMs", s.blockMs, 20.0, 1000.0);
    readBoundedDouble(file, L"Parameters", L"CrossfadeMs", s.crossfadeMs, 10.0, 100.0);
    readBoundedDouble(file, L"Parameters", L"ContextMs", s.contextMs, 500.0, 3000.0);
    double f0 = static_cast<double>(s.f0Method);
    readBoundedDouble(file, L"Parameters", L"F0Method", f0, 0.0, 2.0);
    s.f0Method = static_cast<int>(std::round(f0));
    readBoundedDouble(file, L"Parameters", L"Mix", s.mix, 0.0, 100.0);
    readBoundedDouble(file, L"Parameters", L"OutputGain", s.outputGain, -18.0, 12.0);
    readBool(file, L"Parameters", L"GpuPriority", s.gpuPriority);
    readBoundedDouble(file, L"Parameters", L"MaxLatencyMs", s.maxLatencyMs,
                      rvc::kMinMaxLatencyMs, rvc::kMaxMaxLatencyMs);
}

std::string trimAscii(std::string s)
{
    auto isSpace = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

void importKoordAsioHints(AppSettings& s)
{
    const std::wstring profile = getUserProfileDir();
    if (profile.empty())
        return;
    const std::wstring tomlPath = profile + L"\\.KoordASIO.toml";
    if (!wideFileExists(tomlPath))
        return;

    std::ifstream in(tomlPath);
    if (!in)
        return;

    std::string section;
    std::string line;
    while (std::getline(in, line)) {
        const auto hash = line.find('#');
        if (hash != std::string::npos)
            line.resize(hash);
        line = trimAscii(line);
        if (line.empty())
            continue;
        if (line.front() == '[' && line.back() == ']') {
            section = trimAscii(line.substr(1, line.size() - 2));
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = trimAscii(line.substr(0, eq));
        std::string val = trimAscii(line.substr(eq + 1));
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"')
            val = val.substr(1, val.size() - 2);
        if (key == "device" && !val.empty()) {
            if (section == "input" && s.inputDeviceName.empty())
                s.inputDeviceName = utf8ToWide(val);
            else if (section == "output" && s.outputDeviceName.empty())
                s.outputDeviceName = utf8ToWide(val);
        }
    }
}

std::string trimTrailingSeparators(std::string path)
{
    while (path.size() > 3 && (path.back() == '\\' || path.back() == '/'))
        path.pop_back();
    return path;
}

std::string joinPath(const std::string& root, const char* relative)
{
    if (root.empty())
        return {};
    return trimTrailingSeparators(root) + "\\" + relative;
}

void ensureUtf16IniFile(const std::wstring& file)
{
    if (wideFileExists(file))
        return;
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        const unsigned char bom[2] = {0xFF, 0xFE};
        DWORD written = 0;
        WriteFile(h, bom, sizeof(bom), &written, nullptr);
        CloseHandle(h);
    }
}

} // namespace

std::wstring utf8ToWide(const std::string& text)
{
    if (text.empty())
        return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (length <= 0)
        return {};
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, result.data(), length);
    if (!result.empty() && result.back() == L'\0')
        result.pop_back();
    return result;
}

std::string wideToUtf8(const std::wstring& text)
{
    if (text.empty())
        return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (length <= 0)
        return {};
    std::string result(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, result.data(), length, nullptr, nullptr);
    if (!result.empty() && result.back() == '\0')
        result.pop_back();
    return result;
}

bool pathIsFile(const std::string& utf8Path)
{
    if (utf8Path.empty())
        return false;
    const DWORD attrs = GetFileAttributesW(utf8ToWide(utf8Path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool pathIsDirectory(const std::string& utf8Path)
{
    if (utf8Path.empty())
        return false;
    const DWORD attrs = GetFileAttributesW(utf8ToWide(utf8Path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool is64BitExecutable(const std::string& utf8Path)
{
    DWORD binaryType = 0;
    return GetBinaryTypeW(utf8ToWide(utf8Path).c_str(), &binaryType) != FALSE
        && binaryType == SCS_64BIT_BINARY;
}

std::string validateRvcPaths(const AppSettings& s)
{
    if (s.rvcRoot.empty()) return "Select the RVC package root folder.";
    if (!pathIsDirectory(s.rvcRoot)) return "RVC root folder does not exist.";
    if (!pathIsFile(joinPath(s.rvcRoot, "infer\\rtrvc.py"))) return "RVC source not found: infer\\rtrvc.py.";
    if (!pathIsFile(joinPath(s.rvcRoot, "configs\\config.py"))) return "RVC source not found: configs\\config.py.";
    if (s.pythonPath.empty()) return "runtime\\python.exe not found; select Python manually.";
    if (!pathIsFile(s.pythonPath)) return "Selected Python executable does not exist.";
    if (!is64BitExecutable(s.pythonPath)) return "Selected Python must be a 64-bit executable.";
    if (s.modelPath.empty()) return "Select an RVC .pth model.";
    if (!pathIsFile(s.modelPath)) return "Selected .pth model file does not exist.";
    if (!s.indexPath.empty() && !pathIsFile(s.indexPath)) return "Selected .index file does not exist.";
    return {};
}

std::wstring defaultSettingsFilePath(const bool createDirectory)
{
    const std::wstring dir = getLocalAppDataDir() + L"\\GS RVC Realtime";
    if (createDirectory)
        CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\settings.ini";
}

bool loadSettings(AppSettings& s, const std::wstring& customPath, const bool allowMigration)
{
    const std::wstring file = customPath.empty() ? defaultSettingsFilePath(false) : customPath;
    if (wideFileExists(file)) {
        readParametersFromIni(file, s);
        s.inputDeviceId = readIniWide(file, L"Audio", L"InputDeviceId");
        s.inputDeviceName = readIniWide(file, L"Audio", L"InputDeviceName");
        s.outputDeviceId = readIniWide(file, L"Audio", L"OutputDeviceId");
        s.outputDeviceName = readIniWide(file, L"Audio", L"OutputDeviceName");
        readBool(file, L"Audio", L"OffPassthrough", s.offPassthrough);
        readBool(file, L"App", L"AutoStartEngine", s.autoStartEngine);
        readBool(file, L"App", L"CloseToTray", s.minimizeToTray); // backward compat
        readBool(file, L"App", L"MinimizeToTray", s.minimizeToTray);

        double wx = 0.0, wy = 0.0;
        if (parseDouble(wideToUtf8(readIniWide(file, L"App", L"WindowX")), wx)
            && parseDouble(wideToUtf8(readIniWide(file, L"App", L"WindowY")), wy)) {
            s.windowX = static_cast<int>(std::round(wx));
            s.windowY = static_cast<int>(std::round(wy));
        }

        if (customPath.empty())
            s.startAtLogin = isStartAtLoginEnabled();
        return true;
    }

    if (!allowMigration)
        return false;

    // First-run convenience: import existing RVCRealtime VST settings & KoordASIO output hint.
    const std::wstring legacyIni = getLocalAppDataDir() + L"\\RVCRealtime\\settings.ini";
    if (wideFileExists(legacyIni))
        readParametersFromIni(legacyIni, s);

    if (s.pythonPath.empty() && !s.rvcRoot.empty()) {
        const std::string detected = joinPath(s.rvcRoot, "runtime\\python.exe");
        if (pathIsFile(detected))
            s.pythonPath = detected;
    }

    importKoordAsioHints(s);
    if (s.outputDeviceName.empty())
        s.outputDeviceName = L"CABLE Input";

    if (customPath.empty())
        s.startAtLogin = isStartAtLoginEnabled();
    return false;
}

bool saveSettings(const AppSettings& s, const std::wstring& customPath)
{
    const std::wstring file = customPath.empty() ? defaultSettingsFilePath(true) : customPath;
    ensureUtf16IniFile(file);
    bool ok = true;
    ok &= writeIniWide(file, L"Paths", L"RvcRoot", utf8ToWide(s.rvcRoot));
    ok &= writeIniWide(file, L"Paths", L"PythonPath", utf8ToWide(s.pythonPath));
    ok &= writeIniWide(file, L"Paths", L"ModelPath", utf8ToWide(s.modelPath));
    ok &= writeIniWide(file, L"Paths", L"IndexPath", utf8ToWide(s.indexPath));

    ok &= writeIniWide(file, L"Audio", L"InputDeviceId", s.inputDeviceId);
    ok &= writeIniWide(file, L"Audio", L"InputDeviceName", s.inputDeviceName);
    ok &= writeIniWide(file, L"Audio", L"OutputDeviceId", s.outputDeviceId);
    ok &= writeIniWide(file, L"Audio", L"OutputDeviceName", s.outputDeviceName);
    ok &= writeIniWide(file, L"Audio", L"OffPassthrough", s.offPassthrough ? L"1" : L"0");

    ok &= writeIniWide(file, L"App", L"AutoStartEngine", s.autoStartEngine ? L"1" : L"0");
    ok &= writeIniWide(file, L"App", L"MinimizeToTray", s.minimizeToTray ? L"1" : L"0");
    if (s.windowX != kUnsetWindowPos && s.windowY != kUnsetWindowPos) {
        ok &= writeIniWide(file, L"App", L"WindowX", std::to_wstring(s.windowX));
        ok &= writeIniWide(file, L"App", L"WindowY", std::to_wstring(s.windowY));
    }

    ok &= writeIniWide(file, L"Parameters", L"Pitch", formatDouble(s.pitch));
    ok &= writeIniWide(file, L"Parameters", L"Formant", formatDouble(s.formant));
    ok &= writeIniWide(file, L"Parameters", L"IndexRate", formatDouble(s.indexRate));
    ok &= writeIniWide(file, L"Parameters", L"RmsMix", formatDouble(s.rmsMix));
    ok &= writeIniWide(file, L"Parameters", L"Threshold", formatDouble(s.threshold));
    ok &= writeIniWide(file, L"Parameters", L"BlockMs", formatDouble(s.blockMs));
    ok &= writeIniWide(file, L"Parameters", L"CrossfadeMs", formatDouble(s.crossfadeMs));
    ok &= writeIniWide(file, L"Parameters", L"ContextMs", formatDouble(s.contextMs));
    ok &= writeIniWide(file, L"Parameters", L"F0Method", std::to_wstring(s.f0Method));
    ok &= writeIniWide(file, L"Parameters", L"Mix", formatDouble(s.mix));
    ok &= writeIniWide(file, L"Parameters", L"OutputGain", formatDouble(s.outputGain));
    ok &= writeIniWide(file, L"Parameters", L"GpuPriority", s.gpuPriority ? L"1" : L"0");
    ok &= writeIniWide(file, L"Parameters", L"MaxLatencyMs", formatDouble(s.maxLatencyMs));
    return ok;
}

bool isStartAtLoginEnabled()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return false;
    DWORD type = 0;
    DWORD size = 0;
    const LONG res = RegQueryValueExW(key, kRunRegValue, nullptr, &type, nullptr, &size);
    RegCloseKey(key);
    return res == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > sizeof(wchar_t);
}

bool setStartAtLoginEnabled(const bool enabled)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return false;
    LONG res = ERROR_SUCCESS;
    if (enabled) {
        std::vector<wchar_t> exePath(32768, L'\0');
        const DWORD len = GetModuleFileNameW(nullptr, exePath.data(), static_cast<DWORD>(exePath.size()));
        if (len == 0 || len >= exePath.size()) {
            RegCloseKey(key);
            return false;
        }
        const std::wstring cmd = L"\"" + std::wstring(exePath.data(), len) + L"\" --minimized";
        res = RegSetValueExW(key, kRunRegValue, 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(cmd.c_str()),
                             static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        res = RegDeleteValueW(key, kRunRegValue);
        if (res == ERROR_FILE_NOT_FOUND)
            res = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return res == ERROR_SUCCESS;
}

} // namespace gs
