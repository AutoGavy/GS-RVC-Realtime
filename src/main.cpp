#include "audio/WasapiEngine.hpp"
#include "core/Settings.hpp"
#include "core/WorkerClient.hpp"
#include "ui/AppWindow.hpp"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <cwctype>
#include <string>

namespace {

bool argMatches(const wchar_t* arg, const wchar_t* flag)
{
    return _wcsicmp(arg, flag) == 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    bool startMinimized = false;
    bool forceAutoStart = false;
    bool disableAutoStart = false;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            if (argMatches(argv[i], L"--minimized") || argMatches(argv[i], L"/minimized"))
                startMinimized = true;
            else if (argMatches(argv[i], L"--start") || argMatches(argv[i], L"/start")
                     || argMatches(argv[i], L"--autostart"))
                forceAutoStart = true;
            else if (argMatches(argv[i], L"--no-autostart"))
                disableAutoStart = true;
        }
        LocalFree(argv);
    }

    HANDLE singleInstance = CreateMutexW(nullptr, FALSE, L"Local\\GSRVCRealtime_SingleInstance");
    if (singleInstance != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND existing = FindWindowW(gs::AppWindow::kWindowClassName, nullptr)) {
            DWORD existingPid = 0;
            GetWindowThreadProcessId(existing, &existingPid);
            if (existingPid != 0)
                AllowSetForegroundWindow(existingPid);
            PostMessageW(existing, gs::AppWindow::kMsgActivateExisting, 0, 0);
        }
        CloseHandle(singleInstance);
        return 0;
    }

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    gs::AppSettings settings;
    const bool hadExistingConfig = gs::loadSettings(settings);
    if (!hadExistingConfig)
        gs::saveSettings(settings);

    {
        rvc::WorkerClient worker;
        gs::WasapiEngine audio(worker);
        gs::AppWindow window(worker, audio, settings);

        if (window.create(instance, startMinimized, forceAutoStart, disableAutoStart)) {
            MSG msg {};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        // Orderly shutdown: stop audio callbacks first, then stop Python worker.
        audio.stop();
        worker.setEnabled(false);
    }

    if (SUCCEEDED(comHr))
        CoUninitialize();
    if (singleInstance != nullptr)
        CloseHandle(singleInstance);
    return 0;
}
