#include "core/WorkerClient.hpp"
#include "core/RealtimePolicy.hpp"

#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace rvc {
namespace {

constexpr uint32_t kMagic = 0x50564352; // RVCP
constexpr uint32_t kProtocolVersion = 2;
constexpr uint32_t kResetOffset = 68;
constexpr uint32_t kHeaderBytes = 4096;
constexpr uint32_t kMaxFrames = 131072;
constexpr uint32_t kMapBytes = kHeaderBytes + kMaxFrames * sizeof(float) * 2;
constexpr uint32_t kInputOffset = kHeaderBytes;
constexpr uint32_t kOutputOffset = kHeaderBytes + kMaxFrames * sizeof(float);
constexpr uint32_t kStatusTextOffset = 128;
constexpr uint32_t kStatusTextBytes = 512;

template <typename T>
void writeAt(void* const base, const std::size_t offset, const T value)
{
    std::memcpy(static_cast<unsigned char*>(base) + offset, &value, sizeof(T));
}

template <typename T>
T readAt(const void* const base, const std::size_t offset)
{
    T value {};
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(T));
    return value;
}

std::string readStatusText(const void* const base)
{
    char buffer[kStatusTextBytes] {};
    std::memcpy(buffer, static_cast<const unsigned char*>(base) + kStatusTextOffset, kStatusTextBytes - 1);
    buffer[kStatusTextBytes - 1] = '\0';
    return std::string(buffer);
}

void pruneOldLogs(const std::wstring& logDirectory)
{
    WIN32_FIND_DATAW findData {};
    HANDLE find = FindFirstFileW((logDirectory + L"\\instance_*").c_str(), &findData);
    if (find == INVALID_HANDLE_VALUE)
        return;

    struct Entry {
        std::wstring path;
        ULONGLONG writeTime = 0;
    };
    std::vector<Entry> entries;
    do {
        if ((findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            continue;
        ULARGE_INTEGER ft {};
        ft.LowPart = findData.ftLastWriteTime.dwLowDateTime;
        ft.HighPart = findData.ftLastWriteTime.dwHighDateTime;
        entries.push_back({logDirectory + L"\\" + findData.cFileName, ft.QuadPart});
    } while (FindNextFileW(find, &findData));
    FindClose(find);

    constexpr std::size_t kKeepNewest = 10;
    if (entries.size() <= kKeepNewest)
        return;
    std::sort(entries.begin(), entries.end(),
              [](const Entry& a, const Entry& b) { return a.writeTime > b.writeTime; });
    for (std::size_t i = kKeepNewest; i < entries.size(); ++i)
        DeleteFileW(entries[i].path.c_str());
}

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

std::wstring exeDirectory()
{
    std::vector<wchar_t> path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size())
        return {};
    std::wstring result(path.data(), length);
    const std::size_t separator = result.find_last_of(L"\\/");
    return separator == std::wstring::npos ? std::wstring() : result.substr(0, separator);
}

bool isFile(const std::wstring& path)
{
    if (path.empty())
        return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool ensureDirectory(const std::wstring& path, std::string& error)
{
    if (CreateDirectoryW(path.c_str(), nullptr) != FALSE)
        return true;
    const DWORD code = GetLastError();
    if (code == ERROR_ALREADY_EXISTS) {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            return true;
    }
    error = "Cannot create " + wideToUtf8(path) + " (Windows error " + std::to_string(code) + ")";
    return false;
}

std::wstring temporaryLogDirectory(std::string& error)
{
    std::vector<wchar_t> temporaryPath(32768, L'\0');
    const DWORD length = GetTempPathW(static_cast<DWORD>(temporaryPath.size()), temporaryPath.data());
    if (length == 0 || length >= temporaryPath.size()) {
        error = "Windows temporary directory is unavailable (Windows error " + std::to_string(GetLastError()) + ")";
        return {};
    }

    std::wstring productDirectory(temporaryPath.data(), length);
    if (!productDirectory.empty() && productDirectory.back() != L'\\')
        productDirectory += L'\\';
    productDirectory += L"GSRVCRealtime";
    if (!ensureDirectory(productDirectory, error))
        return {};

    const std::wstring logDirectory = productDirectory + L"\\logs";
    if (!ensureDirectory(logDirectory, error))
        return {};
    return logDirectory;
}

std::string jsonEscape(const std::string& text)
{
    std::ostringstream out;
    for (const unsigned char ch : text) {
        switch (ch) {
        case '\\': out << "\\\\"; break;
        case '"': out << "\\\""; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            if (ch < 0x20)
                out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(ch);
            else
                out << static_cast<char>(ch);
        }
    }
    return out.str();
}

std::string quoteArg(const std::string& text)
{
    return "\"" + text + "\"";
}

} // namespace

struct WorkerClient::Ipc {
    HANDLE mapping = nullptr;
    HANDLE requestEvent = nullptr;
    HANDLE responseEvent = nullptr;
    HANDLE process = nullptr;
    HANDLE processThread = nullptr;
    HANDLE job = nullptr;
    void* view = nullptr;
    std::string mapName;
    std::string requestName;
    std::string responseName;
    std::string configPath;
    uint32_t sequence = 0;
    int requestedGpuPriority = -1;
    bool haveOriginalGpuPriority = false;
    D3DKMT_SCHEDULINGPRIORITYCLASS originalGpuPriority = D3DKMT_SCHEDULINGPRIORITYCLASS_NORMAL;

    ~Ipc()
    {
        if (view != nullptr)
            UnmapViewOfFile(view);
        if (mapping != nullptr)
            CloseHandle(mapping);
        if (requestEvent != nullptr)
            CloseHandle(requestEvent);
        if (responseEvent != nullptr)
            CloseHandle(responseEvent);
        if (processThread != nullptr)
            CloseHandle(processThread);
        if (process != nullptr)
            CloseHandle(process);
        if (job != nullptr)
            CloseHandle(job);
    }
};

WorkerClient::WorkerClient()
{
    parameters_[kParamPitch].store(12.0f);
    parameters_[kParamFormant].store(0.0f);
    parameters_[kParamIndexRate].store(0.0f);
    parameters_[kParamRmsMix].store(0.0f);
    parameters_[kParamThreshold].store(-60.0f);
    parameters_[kParamBlockMs].store(200.0f);
    parameters_[kParamCrossfadeMs].store(90.0f);
    parameters_[kParamExtraMs].store(2500.0f);
    parameters_[kParamF0Method].store(0.0f);
    parameters_[kParamDryWet].store(1.0f);
    parameters_[kParamOutputGain].store(12.0f);
    parameters_[kParamGpuPriority].store(1.0f);
    parameters_[kParamMaxLatencyMs].store(kDefaultMaxLatencyMs);

    wakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    thread_ = std::thread(&WorkerClient::threadMain, this);
}

WorkerClient::~WorkerClient()
{
    stopRequested_.store(true, std::memory_order_release);
    if (wakeEvent_)
        SetEvent(static_cast<HANDLE>(wakeEvent_));
    if (thread_.joinable())
        thread_.join();
    if (wakeEvent_) {
        CloseHandle(static_cast<HANDLE>(wakeEvent_));
        wakeEvent_ = nullptr;
    }
}

void WorkerClient::setEnabled(const bool enabled) noexcept
{
    if (enabled_.exchange(enabled, std::memory_order_acq_rel) != enabled) {
        configVersion_.fetch_add(1, std::memory_order_release);
        if (wakeEvent_)
            SetEvent(static_cast<HANDLE>(wakeEvent_));
    }
}

void WorkerClient::setSampleRate(const double sampleRate) noexcept
{
    if (sampleRate > 0.0 && std::abs(sampleRate_.load(std::memory_order_relaxed) - sampleRate) > 0.5) {
        sampleRate_.store(sampleRate, std::memory_order_relaxed);
        configVersion_.fetch_add(1, std::memory_order_release);
        if (wakeEvent_)
            SetEvent(static_cast<HANDLE>(wakeEvent_));
    }
}

void WorkerClient::setParameter(const ParameterId id, const float value) noexcept
{
    if (id >= kParameterCount || !std::isfinite(value))
        return;
    const float bounded = id == kParamMaxLatencyMs
        ? std::clamp(value, kMinMaxLatencyMs, kMaxMaxLatencyMs) : value;
    const float old = parameters_[id].exchange(bounded, std::memory_order_relaxed);
    if ((id == kParamBlockMs || id == kParamCrossfadeMs || id == kParamExtraMs) && std::abs(old - bounded) > 0.01f) {
        configVersion_.fetch_add(1, std::memory_order_release);
        if (wakeEvent_)
            SetEvent(static_cast<HANDLE>(wakeEvent_));
    } else if (id == kParamGpuPriority && std::abs(old - bounded) > 0.01f && wakeEvent_) {
        SetEvent(static_cast<HANDLE>(wakeEvent_));
    }
}

void WorkerClient::setPath(const StateId id, const char* const value)
{
    if (value == nullptr)
        return;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(pathsMutex_);
        std::string* target = nullptr;
        switch (id) {
        case kStateModelPath: target = &paths_.model; break;
        case kStateIndexPath: target = &paths_.index; break;
        case kStateRvcRoot: target = &paths_.rvcRoot; break;
        case kStatePythonPath: target = &paths_.python; break;
        default: return;
        }
        if (*target != value) {
            *target = value;
            changed = true;
        }
    }
    if (changed) {
        configVersion_.fetch_add(1, std::memory_order_release);
        if (wakeEvent_)
            SetEvent(static_cast<HANDLE>(wakeEvent_));
    }
}

void WorkerClient::setWorkerScriptOverride(const std::wstring& path)
{
    std::lock_guard<std::mutex> lock(pathsMutex_);
    workerScriptOverride_ = path;
}

std::wstring WorkerClient::resolveWorkerScriptPath() const
{
    {
        std::lock_guard<std::mutex> lock(pathsMutex_);
        if (!workerScriptOverride_.empty() && isFile(workerScriptOverride_))
            return workerScriptOverride_;
    }
    const std::wstring dir = exeDirectory();
    if (dir.empty())
        return {};
    const std::wstring candidates[] = {
        dir + L"\\worker\\rvc_worker.py",
        dir + L"\\..\\worker\\rvc_worker.py",
        dir + L"\\..\\..\\worker\\rvc_worker.py",
        dir + L"\\RVCRealtime.resources\\worker\\rvc_worker.py",
    };
    for (const auto& candidate : candidates) {
        if (isFile(candidate))
            return candidate;
    }
    return {};
}

std::size_t WorkerClient::pushInput(const float* const samples, const std::size_t count) noexcept
{
    if (!isReady())
        return 0;
    const std::size_t pushed = inputRing_.push(samples, count, nullptr, realtimeSeconds());
    if (pushed != count) {
        countDroppedSamples(count - pushed);
        inputOverflow_.store(true, std::memory_order_release);
        if (wakeEvent_)
            SetEvent(static_cast<HANDLE>(wakeEvent_));
    } else if (inputRing_.readable() >= blockFrames_.load(std::memory_order_relaxed) && wakeEvent_) {
        SetEvent(static_cast<HANDLE>(wakeEvent_));
    }
    return pushed;
}

std::size_t WorkerClient::popOutput(float* const samples, const std::size_t count) noexcept
{
    if (!isReady())
        return 0;
    // Silently discard leftovers from previous worker sessions without counting them as drops.
    outputRing_.discardBefore(silentFlushBefore_.load(std::memory_order_acquire));
    countDroppedSamples(outputRing_.discardBefore(discardOutputBefore_.load(std::memory_order_acquire)));
    const double now = realtimeSeconds();
    countDroppedSamples(outputRing_.discardExpired(now - maxLatencySeconds()));
    const double enteredAt = outputRing_.oldestTimestamp();
    audioAgeMs_.store(enteredAt > 0.0 ? static_cast<float>(std::max(0.0, now - enteredAt) * 1000.0) : 0.0f,
                      std::memory_order_relaxed);
    return outputRing_.pop(samples, count);
}

double WorkerClient::maxLatencySeconds() const noexcept
{
    return parameters_[kParamMaxLatencyMs].load(std::memory_order_relaxed) / 1000.0;
}

void WorkerClient::countDroppedSamples(const std::size_t samples) noexcept
{
    if (samples == 0)
        return;
    const auto frames = std::max<uint32_t>(1, blockFrames_.load(std::memory_order_relaxed));
    droppedBlocks_.fetch_add(static_cast<uint32_t>((samples + frames - 1) / frames), std::memory_order_relaxed);
}

void WorkerClient::markDiscontinuity() noexcept
{
    resetStream_ = true;
    discardOutputBefore_.store(outputRing_.writePosition(), std::memory_order_release);
}

std::string WorkerClient::statusText() const
{
    std::lock_guard<std::mutex> lock(statusTextMutex_);
    return statusText_;
}

std::string WorkerClient::gpuPriorityText() const
{
    std::lock_guard<std::mutex> lock(statusTextMutex_);
    return gpuPriorityText_;
}

void WorkerClient::updateGpuPriority()
{
    if (!ipc_ || !ipc_->process)
        return;
    const int requested = parameters_[kParamGpuPriority].load(std::memory_order_relaxed) >= 0.5f ? 1 : 0;
    if (ipc_->requestedGpuPriority == requested)
        return;
    ipc_->requestedGpuPriority = requested;
    auto report = [this](const std::string& text) {
        std::lock_guard<std::mutex> lock(statusTextMutex_);
        gpuPriorityText_ = text;
    };
    const HMODULE gdi = LoadLibraryExW(L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto setPriority = gdi ? reinterpret_cast<decltype(&D3DKMTSetProcessSchedulingPriorityClass)>(
        GetProcAddress(gdi, "D3DKMTSetProcessSchedulingPriorityClass")) : nullptr;
    const auto getPriority = gdi ? reinterpret_cast<decltype(&D3DKMTGetProcessSchedulingPriorityClass)>(
        GetProcAddress(gdi, "D3DKMTGetProcessSchedulingPriorityClass")) : nullptr;
    if (!setPriority || !getPriority) {
        if (gdi) FreeLibrary(gdi);
        report("GPU priority: API unavailable");
        return;
    }
    LONG result = 0;
    if (!ipc_->haveOriginalGpuPriority) {
        result = getPriority(ipc_->process, &ipc_->originalGpuPriority);
        ipc_->haveOriginalGpuPriority = result >= 0;
    }
    auto actual = ipc_->originalGpuPriority;
    const auto target = requested ? D3DKMT_SCHEDULINGPRIORITYCLASS_HIGH : ipc_->originalGpuPriority;
    if (result >= 0) result = setPriority(ipc_->process, target);
    if (result >= 0) result = getPriority(ipc_->process, &actual);
    FreeLibrary(gdi);
    if (result < 0) {
        std::ostringstream message;
        message << "GPU priority: request/readback failed (0x" << std::hex << static_cast<uint32_t>(result) << ")";
        report(message.str());
    } else if (actual != target) {
        report("GPU priority: requested class not confirmed");
    } else {
        report(requested ? "GPU priority: HIGH accepted (best effort)" : "GPU priority: OFF (original restored)");
    }
}

WorkerClient::Paths WorkerClient::pathsSnapshot() const
{
    std::lock_guard<std::mutex> lock(pathsMutex_);
    return paths_;
}

void WorkerClient::setStatus(const int status, const std::string& text)
{
    status_.store(status, std::memory_order_release);
    std::lock_guard<std::mutex> lock(statusTextMutex_);
    statusText_ = text;
}

uint32_t WorkerClient::calculateBlockFrames() const noexcept
{
    const double sampleRate = sampleRate_.load(std::memory_order_relaxed);
    const double zc = std::max(1.0, std::floor(sampleRate / 100.0));
    const double seconds = parameters_[kParamBlockMs].load(std::memory_order_relaxed) / 1000.0;
    const auto frames = static_cast<uint32_t>(std::round(seconds * sampleRate / zc) * zc);
    return std::clamp<uint32_t>(frames, static_cast<uint32_t>(zc), kMaxFrames);
}

std::string WorkerClient::writeWorkerConfig(const Paths& paths, std::string& error) const
{
    const DWORD pid = GetCurrentProcessId();
    const std::wstring logDirectory = temporaryLogDirectory(error);
    if (logDirectory.empty())
        return {};
    pruneOldLogs(logDirectory);

    std::wostringstream name;
    name << logDirectory << L"\\instance_" << pid << L"_" << GetTickCount64() << L".json";
    const std::wstring configPath = name.str();
    HANDLE file = CreateFileW(configPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = "Cannot create " + wideToUtf8(configPath) + " (Windows error "
            + std::to_string(GetLastError()) + ")";
        return {};
    }

    std::ostringstream json;
    json << "{\n"
         << "  \"rvc_root\": \"" << jsonEscape(paths.rvcRoot) << "\",\n"
         << "  \"model_path\": \"" << jsonEscape(paths.model) << "\",\n"
         << "  \"index_path\": \"" << jsonEscape(paths.index) << "\",\n"
         << "  \"sample_rate\": " << static_cast<uint32_t>(sampleRate_.load()) << ",\n"
         << "  \"block_ms\": " << parameters_[kParamBlockMs].load() << ",\n"
         << "  \"crossfade_ms\": " << parameters_[kParamCrossfadeMs].load() << ",\n"
         << "  \"extra_ms\": " << parameters_[kParamExtraMs].load() << "\n"
         << "}\n";
    const std::string contents = json.str();
    DWORD bytesWritten = 0;
    const BOOL written = WriteFile(file, contents.data(), static_cast<DWORD>(contents.size()), &bytesWritten, nullptr);
    const DWORD writeError = written != FALSE ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (written == FALSE || bytesWritten != static_cast<DWORD>(contents.size())) {
        DeleteFileW(configPath.c_str());
        error = "Cannot write " + wideToUtf8(configPath) + " (Windows error "
            + std::to_string(writeError) + ")";
        return {};
    }
    error.clear();
    return wideToUtf8(configPath);
}

bool WorkerClient::launchWorker(const Paths& paths, const uint64_t)
{
    ipc_ = std::make_unique<Ipc>();
    const DWORD pid = GetCurrentProcessId();
    static std::atomic<uint32_t> instanceCounter {0};
    const uint32_t instance = instanceCounter.fetch_add(1);
    const std::string id = std::to_string(pid) + "_" + std::to_string(instance) + "_" + std::to_string(GetTickCount64());
    ipc_->mapName = "Local\\GSRVC_" + id + "_map";
    ipc_->requestName = "Local\\GSRVC_" + id + "_request";
    ipc_->responseName = "Local\\GSRVC_" + id + "_response";

    const std::wstring mapName = utf8ToWide(ipc_->mapName);
    const std::wstring requestName = utf8ToWide(ipc_->requestName);
    const std::wstring responseName = utf8ToWide(ipc_->responseName);
    ipc_->mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, kMapBytes, mapName.c_str());
    ipc_->requestEvent = CreateEventW(nullptr, FALSE, FALSE, requestName.c_str());
    ipc_->responseEvent = CreateEventW(nullptr, FALSE, FALSE, responseName.c_str());
    if (ipc_->mapping == nullptr || ipc_->requestEvent == nullptr || ipc_->responseEvent == nullptr) {
        setStatus(kStatusError, "IPC initialization failed");
        stopWorker();
        return false;
    }

    ipc_->view = MapViewOfFile(ipc_->mapping, FILE_MAP_ALL_ACCESS, 0, 0, kMapBytes);
    if (ipc_->view == nullptr) {
        setStatus(kStatusError, "Shared memory mapping failed");
        stopWorker();
        return false;
    }
    std::memset(ipc_->view, 0, kMapBytes);
    writeAt<uint32_t>(ipc_->view, 0, kMagic);
    writeAt<uint32_t>(ipc_->view, 4, kProtocolVersion);
    writeAt<int32_t>(ipc_->view, 8, kStatusStarting);

    std::string configError;
    ipc_->configPath = writeWorkerConfig(paths, configError);
    if (ipc_->configPath.empty()) {
        setStatus(kStatusError, configError.empty() ? "Could not write worker configuration" : configError);
        stopWorker();
        return false;
    }

    const std::wstring workerScript = resolveWorkerScriptPath();
    if (workerScript.empty()) {
        setStatus(kStatusError, "worker\\rvc_worker.py is missing next to executable");
        stopWorker();
        return false;
    }

    // Create a Job Object so the Python CUDA worker never leaks as an orphan
    // even if the host process terminates unexpectedly.
    ipc_->job = CreateJobObjectW(nullptr, nullptr);
    if (ipc_->job != nullptr) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info {};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(ipc_->job, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }

    std::string command = quoteArg(paths.python) + " -I " + quoteArg(wideToUtf8(workerScript))
        + " --map " + quoteArg(ipc_->mapName)
        + " --request " + quoteArg(ipc_->requestName)
        + " --response " + quoteArg(ipc_->responseName)
        + " --config " + quoteArg(ipc_->configPath);
    std::wstring commandWide = utf8ToWide(command);
    std::vector<wchar_t> commandBuffer(commandWide.begin(), commandWide.end());
    commandBuffer.push_back(L'\0');

    STARTUPINFOW startup {};
    startup.cb = sizeof(startup);
    SECURITY_ATTRIBUTES security {};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;
    const std::wstring logPath = utf8ToWide(ipc_->configPath + ".process.log");
    HANDLE logFile = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (logFile != INVALID_HANDLE_VALUE) {
        startup.dwFlags |= STARTF_USESTDHANDLES;
        startup.hStdOutput = logFile;
        startup.hStdError = logFile;
        startup.hStdInput = nullptr;
    }

    PROCESS_INFORMATION process {};
    const std::wstring cwd = utf8ToWide(paths.rvcRoot);
    const BOOL inheritHandles = logFile != INVALID_HANDLE_VALUE;
    const std::wstring application = utf8ToWide(paths.python);
    const DWORD flags = CREATE_NO_WINDOW | (ipc_->job != nullptr ? CREATE_SUSPENDED : 0);
    const BOOL launched = CreateProcessW(application.c_str(), commandBuffer.data(), nullptr, nullptr, inheritHandles,
                                         flags, nullptr, cwd.c_str(), &startup, &process);
    if (logFile != INVALID_HANDLE_VALUE)
        CloseHandle(logFile);
    if (!launched) {
        setStatus(kStatusError, "Python worker launch failed (error " + std::to_string(GetLastError()) + ")");
        stopWorker();
        return false;
    }

    if (ipc_->job != nullptr) {
        AssignProcessToJobObject(ipc_->job, process.hProcess);
        ResumeThread(process.hThread);
    }

    ipc_->process = process.hProcess;
    ipc_->processThread = process.hThread;
    {
        std::lock_guard<std::mutex> lock(statusTextMutex_);
        gpuPriorityText_ = "GPU priority: pending worker initialization";
    }
    setStatus(kStatusLoading, "Loading RVC model");
    return true;
}

void WorkerClient::stopWorker()
{
    const bool wasReady = ready_.exchange(false, std::memory_order_acq_rel);
    std::string configToRemove;
    if (ipc_)
        configToRemove = ipc_->configPath;
    if (ipc_ && ipc_->view != nullptr && ipc_->requestEvent != nullptr) {
        writeAt<int32_t>(ipc_->view, 8, -2);
        SetEvent(ipc_->requestEvent);
    }
    if (ipc_ && ipc_->process != nullptr) {
        // When stopping mid-loading, Python has not entered its event wait loop yet;
        // use a brief grace window so toggling off feels responsive.
        const DWORD graceMs = wasReady ? 1200u : 250u;
        if (WaitForSingleObject(ipc_->process, graceMs) == WAIT_TIMEOUT)
            TerminateProcess(ipc_->process, 0);
    }
    ipc_.reset();
    if (!configToRemove.empty())
        DeleteFileW(utf8ToWide(configToRemove).c_str());
    audioAgeMs_.store(0.0f, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(statusTextMutex_);
        gpuPriorityText_ = "GPU priority: no active worker";
    }
}

bool WorkerClient::processOneBlock()
{
    if (!ipc_ || !ipc_->view)
        return false;
    const uint32_t frames = blockFrames_.load(std::memory_order_relaxed);
    if (inputOverflow_.exchange(false, std::memory_order_acq_rel)) {
        countDroppedSamples(inputRing_.discard(inputRing_.readable()));
        markDiscontinuity();
        return true;
    }
    const auto discarded = trimStaleAudio(inputRing_, frames, realtimeSeconds() - maxLatencySeconds());
    if (discarded != 0) {
        countDroppedSamples(discarded);
        markDiscontinuity();
    }
    if (inputRing_.readable() < frames)
        return true;
    if (requestBuffer_.size() < frames) {
        requestBuffer_.resize(frames);
        responseBuffer_.resize(frames);
        requestTimes_.resize(frames);
    }
    if (inputRing_.pop(requestBuffer_.data(), frames, requestTimes_.data()) != frames)
        return true;

    const uint32_t sequence = ++ipc_->sequence;
    writeAt<uint32_t>(ipc_->view, 12, sequence);
    writeAt<uint32_t>(ipc_->view, 20, frames);
    writeAt<uint32_t>(ipc_->view, 24, static_cast<uint32_t>(sampleRate_.load(std::memory_order_relaxed)));
    writeAt<float>(ipc_->view, 32, parameters_[kParamPitch].load(std::memory_order_relaxed));
    writeAt<float>(ipc_->view, 36, parameters_[kParamFormant].load(std::memory_order_relaxed));
    writeAt<float>(ipc_->view, 40, parameters_[kParamIndexRate].load(std::memory_order_relaxed));
    writeAt<float>(ipc_->view, 44, parameters_[kParamRmsMix].load(std::memory_order_relaxed));
    writeAt<float>(ipc_->view, 48, parameters_[kParamThreshold].load(std::memory_order_relaxed));
    writeAt<uint32_t>(ipc_->view, 64, static_cast<uint32_t>(std::round(parameters_[kParamF0Method].load(std::memory_order_relaxed))));
    writeAt<uint32_t>(ipc_->view, kResetOffset, resetStream_ ? 1u : 0u);
    resetStream_ = false;
    std::memcpy(static_cast<unsigned char*>(ipc_->view) + kInputOffset, requestBuffer_.data(), frames * sizeof(float));
    SetEvent(ipc_->requestEvent);

    const DWORD timeout = std::max<DWORD>(5000, static_cast<DWORD>(parameters_[kParamBlockMs].load() * 8.0f));
    const DWORD wait = WaitForSingleObject(ipc_->responseEvent, timeout);
    if (wait != WAIT_OBJECT_0) {
        setStatus(kStatusError, "RVC inference timed out");
        return false;
    }
    if (readAt<uint32_t>(ipc_->view, 16) != sequence) {
        droppedBlocks_.fetch_add(1, std::memory_order_relaxed);
        setStatus(kStatusError, "RVC response sequence mismatch");
        return false;
    }

    const int workerState = readAt<int32_t>(ipc_->view, 8);
    if (workerState < 0) {
        const std::string text = readStatusText(ipc_->view);
        setStatus(kStatusError, !text.empty() ? text : "Worker error");
        return false;
    }

    inferMs_.store(readAt<float>(ipc_->view, 56), std::memory_order_relaxed);
    if (responseExpired(requestTimes_.front(), realtimeSeconds(), maxLatencySeconds())
        || inputOverflow_.load(std::memory_order_acquire)) {
        countDroppedSamples(frames);
        markDiscontinuity();
        return true;
    }
    std::memcpy(responseBuffer_.data(), static_cast<unsigned char*>(ipc_->view) + kOutputOffset, frames * sizeof(float));
    if (outputRing_.push(responseBuffer_.data(), frames, requestTimes_.data()) != frames) {
        countDroppedSamples(frames);
        markDiscontinuity();
    }
    return true;
}

void WorkerClient::threadMain()
{
    auto waitOrSleep = [this](DWORD ms) {
        if (wakeEvent_)
            WaitForSingleObject(static_cast<HANDLE>(wakeEvent_), ms);
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    };

    uint64_t activeVersion = 0;
    while (!stopRequested_.load(std::memory_order_acquire)) {
        const bool enabled = enabled_.load(std::memory_order_acquire);
        const uint64_t requestedVersion = configVersion_.load(std::memory_order_acquire);
        if (!enabled) {
            if (ipc_)
                stopWorker();
            setStatus(kStatusOff, "Off");
            {
                std::lock_guard<std::mutex> lock(statusTextMutex_);
                gpuPriorityText_ = "GPU priority: engine off";
            }
            waitOrSleep(500);
            continue;
        }

        if (!ipc_ || activeVersion != requestedVersion) {
            stopWorker();
            const Paths paths = pathsSnapshot();
            if (paths.model.empty() || paths.rvcRoot.empty() || paths.python.empty()) {
                setStatus(kStatusError, "Select RVC root, Python runtime, and .pth model");
                waitOrSleep(500);
                continue;
            }
            activeVersion = requestedVersion;
            blockFrames_.store(calculateBlockFrames(), std::memory_order_relaxed);
            latencyFrames_.store(blockFrames_.load() * 2, std::memory_order_relaxed);
            droppedBlocks_.store(0, std::memory_order_relaxed);
            inferMs_.store(0.0f, std::memory_order_relaxed);
            audioAgeMs_.store(0.0f, std::memory_order_relaxed);
            if (!launchWorker(paths, activeVersion)) {
                waitOrSleep(500);
                continue;
            }
        }

        if (!ready_.load(std::memory_order_acquire)) {
            const int workerState = readAt<int32_t>(ipc_->view, 8);
            const std::string workerText = readStatusText(ipc_->view);
            if (workerState == kStatusReady) {
                inputRing_.discard(inputRing_.readable());
                inputOverflow_.store(false, std::memory_order_release);
                resetStream_ = true;
                // Silently flush any stale samples left in outputRing_ from a previous session
                // so restarting/switching models never adds bogus drop counts.
                const std::size_t boundary = outputRing_.writePosition();
                silentFlushBefore_.store(boundary, std::memory_order_release);
                discardOutputBefore_.store(boundary, std::memory_order_release);
                // Timestamp 0.0 marks synthetic startup silence (exempt from latency-budget drops).
                outputRing_.pushZeros(latencyFrames_.load(std::memory_order_relaxed), 0.0);
                setStatus(kStatusReady, !workerText.empty() ? workerText : "Ready");
                ready_.store(true, std::memory_order_release);
            } else if (workerState < 0) {
                setStatus(kStatusError, !workerText.empty() ? workerText : "Model load failed");
                stopWorker();
                waitOrSleep(500);
                continue;
            } else if (!workerText.empty()) {
                setStatus(kStatusLoading, workerText);
            }
            if (WaitForSingleObject(ipc_->process, 0) == WAIT_OBJECT_0) {
                if (workerState >= 0) {
                    DWORD exitCode = 0;
                    GetExitCodeProcess(ipc_->process, &exitCode);
                    setStatus(kStatusError, "Python worker exited with code " + std::to_string(exitCode));
                }
                stopWorker();
                waitOrSleep(500);
                continue;
            }
            waitOrSleep(20);
            continue;
        }

        updateGpuPriority();
        if (!processOneBlock()) {
            ready_.store(false, std::memory_order_release);
            stopWorker();
            waitOrSleep(300);
            continue;
        }
        if (inputRing_.readable() < blockFrames_.load(std::memory_order_relaxed))
            waitOrSleep(15);
    }
    stopWorker();
}

} // namespace rvc
