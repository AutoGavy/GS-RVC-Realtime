#include "ui/AppWindow.hpp"
#include "core/RealtimePolicy.hpp"

#include <dwmapi.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>

namespace gs {
namespace {

constexpr UINT_PTR kUiTimerId = 1;
constexpr UINT kVisibleTimerMs = 33;
constexpr UINT kHiddenTimerMs = 500;

constexpr D2D1_COLOR_F kColBg         = {18.f / 255.f, 20.f / 255.f, 23.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColHeader     = {235.f / 255.f, 234.f / 255.f, 228.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColHeaderInk  = {23.f / 255.f, 25.f / 255.f, 27.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColHeaderMute = {92.f / 255.f, 96.f / 255.f, 98.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColPanel      = {31.f / 255.f, 34.f / 255.f, 38.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColPanelHover = {41.f / 255.f, 45.f / 255.f, 51.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColBorder     = {54.f / 255.f, 59.f / 255.f, 66.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColTrack      = {19.f / 255.f, 21.f / 255.f, 24.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColText       = {234.f / 255.f, 233.f / 255.f, 227.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColMuted      = {150.f / 255.f, 154.f / 255.f, 160.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColAccent     = {41.f / 255.f, 158.f / 255.f, 130.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColAccentHov  = {52.f / 255.f, 178.f / 255.f, 147.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColToggleRed  = {194.f / 255.f, 44.f / 255.f, 50.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColToggleRedH = {214.f / 255.f, 56.f / 255.f, 62.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColAmber      = {232.f / 255.f, 168.f / 255.f, 52.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColGreen      = {48.f / 255.f, 196.f / 255.f, 141.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColRedText    = {235.f / 255.f, 88.f / 255.f, 92.f / 255.f, 1.f};

template <typename T>
void safeRelease(T*& ptr) noexcept
{
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool rectContains(const D2D1_RECT_F& r, const float x, const float y) noexcept
{
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

D2D1_ROUNDED_RECT roundedRect(const D2D1_RECT_F& r, const float radius = 5.0f) noexcept
{
    return D2D1::RoundedRect(r, radius, radius);
}

const wchar_t* f0MethodName(const int idx)
{
    switch (idx) {
    case 1: return L"FCPE";
    case 2: return L"PM";
    default: return L"RMVPE";
    }
}

const wchar_t* statusLabel(const int status)
{
    switch (status) {
    case rvc::kStatusStarting: return L"STARTING";
    case rvc::kStatusLoading:  return L"LOADING MODEL";
    case rvc::kStatusReady:    return L"READY";
    case rvc::kStatusError:    return L"ERROR";
    default:                   return L"ENGINE OFF";
    }
}

TrayVisualState toTrayState(const int workerStatus, const bool hasValidationError)
{
    if (hasValidationError || workerStatus == rvc::kStatusError)
        return TrayVisualState::Error;
    if (workerStatus == rvc::kStatusReady)
        return TrayVisualState::Ready;
    if (workerStatus == rvc::kStatusStarting || workerStatus == rvc::kStatusLoading)
        return TrayVisualState::Loading;
    return TrayVisualState::Off;
}

float linearPeakToMeter(const float linear) noexcept
{
    if (linear <= 1e-4f)
        return 0.0f;
    const float db = 20.0f * std::log10(linear);
    return std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
}

std::wstring parentDirectoryWide(const std::string& utf8Path)
{
    const std::wstring w = utf8ToWide(utf8Path);
    const auto sep = w.find_last_of(L"\\/");
    return sep == std::wstring::npos ? std::wstring() : w.substr(0, sep);
}

bool pickFileOrFolderDialog(HWND owner, const bool folderOnly, const wchar_t* title,
                            const wchar_t* filterName, const wchar_t* filterSpec,
                            const std::wstring& initialDir, std::wstring& selectedOut)
{
    IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || !dialog)
        return false;

    DWORD options = 0;
    dialog->GetOptions(&options);
    options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
    if (folderOnly)
        options |= FOS_PICKFOLDERS;
    else
        options |= FOS_FILEMUSTEXIST;
    dialog->SetOptions(options);
    if (title)
        dialog->SetTitle(title);

    if (!folderOnly && filterName && filterSpec) {
        const COMDLG_FILTERSPEC specs[2] = {
            {filterName, filterSpec},
            {L"All Files", L"*.*"}
        };
        dialog->SetFileTypes(2, specs);
        dialog->SetFileTypeIndex(1);
    }

    if (!initialDir.empty()) {
        IShellItem* folderItem = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(initialDir.c_str(), nullptr, IID_PPV_ARGS(&folderItem)))
            && folderItem) {
            dialog->SetFolder(folderItem);
            folderItem->Release();
        }
    }

    bool ok = false;
    if (SUCCEEDED(dialog->Show(owner))) {
        IShellItem* result = nullptr;
        if (SUCCEEDED(dialog->GetResult(&result)) && result) {
            PWSTR path = nullptr;
            if (SUCCEEDED(result->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                selectedOut = path;
                CoTaskMemFree(path);
                ok = true;
            }
            result->Release();
        }
    }
    dialog->Release();
    return ok;
}

} // namespace

AppWindow::AppWindow(rvc::WorkerClient& worker, WasapiEngine& audio, AppSettings& settings)
    : worker_(worker)
    , audio_(audio)
    , settings_(settings)
{
    buildLayout();
}

AppWindow::~AppWindow()
{
    closeInlineEdit(false);
    if (inlineEditFont_) {
        DeleteObject(inlineEditFont_);
        inlineEditFont_ = nullptr;
    }
    tray_.destroy();
    discardRenderTarget();
    safeRelease(fontTitle_);
    safeRelease(fontSub_);
    safeRelease(fontLabel_);
    safeRelease(fontValue_);
    safeRelease(fontValueCenter_);
    safeRelease(fontPath_);
    safeRelease(fontStatus_);
    safeRelease(fontPill_);
    safeRelease(fontButton_);
    safeRelease(dwriteFactory_);
    safeRelease(d2dFactory_);
}

bool AppWindow::initDeviceIndependentResources()
{
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory_)))
        return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&dwriteFactory_))))
        return false;

    auto makeFmt = [&](IDWriteTextFormat*& out, const float size, const DWRITE_FONT_WEIGHT weight,
                       const DWRITE_TEXT_ALIGNMENT align, const bool ellipsis = true) -> bool {
        if (FAILED(dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, weight,
                                                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                    size, L"en-us", &out)))
            return false;
        out->SetTextAlignment(align);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (ellipsis) {
            IDWriteInlineObject* trimSign = nullptr;
            if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(out, &trimSign)) && trimSign) {
                DWRITE_TRIMMING trimming {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                out->SetTrimming(&trimming, trimSign);
                trimSign->Release();
            }
        }
        return true;
    };

    bool ok = true;
    ok &= makeFmt(fontTitle_, 24.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
    ok &= makeFmt(fontSub_, 11.f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
    ok &= makeFmt(fontLabel_, 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
    ok &= makeFmt(fontValue_, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
    ok &= makeFmt(fontValueCenter_, 13.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    ok &= makeFmt(fontPath_, 12.f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
    ok &= makeFmt(fontStatus_, 13.f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING);
    ok &= makeFmt(fontPill_, 11.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    ok &= makeFmt(fontButton_, 13.5f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    return ok;
}

bool AppWindow::ensureRenderTarget()
{
    if (renderTarget_)
        return true;
    if (!hwnd_ || !d2dFactory_)
        return false;

    RECT rc {};
    GetClientRect(hwnd_, &rc);
    const D2D1_SIZE_U size = D2D1::SizeU(
        std::max<UINT32>(1, static_cast<UINT32>(rc.right - rc.left)),
        std::max<UINT32>(1, static_cast<UINT32>(rc.bottom - rc.top)));

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    props.dpiX = static_cast<float>(dpi_);
    props.dpiY = static_cast<float>(dpi_);

    if (FAILED(d2dFactory_->CreateHwndRenderTarget(
            props, D2D1::HwndRenderTargetProperties(hwnd_, size), &renderTarget_))) {
        return false;
    }
    if (FAILED(renderTarget_->CreateSolidColorBrush(kColText, &brush_))) {
        discardRenderTarget();
        return false;
    }
    return true;
}

void AppWindow::discardRenderTarget()
{
    safeRelease(brush_);
    safeRelease(renderTarget_);
}

void AppWindow::buildLayout()
{
    sliders_.clear();
    buttons_.clear();

    const float pad = 22.0f;
    const float contentRight = kLogicalWidth - pad;

    // Audio routing section (y: 72 .. 178)
    const float audioY = 72.0f;
    buttons_.push_back({ControlId::InputDevice,    {90.f, audioY + 8.f, 520.f, audioY + 34.f}});
    inputMeterRect_ = {532.f, audioY + 15.f, 706.f, audioY + 27.f};
    buttons_.push_back({ControlId::RefreshDevices, {716.f, audioY + 8.f, contentRight - 10.f, audioY + 34.f}});

    buttons_.push_back({ControlId::OutputDevice,   {90.f, audioY + 40.f, 520.f, audioY + 66.f}});
    outputMeterRect_ = {532.f, audioY + 47.f, 706.f, audioY + 59.f};
    audioStatusRect_ = {716.f, audioY + 40.f, contentRight - 8.f, audioY + 66.f};

    // Compact behavior pill row inside audio card
    const float pillY = audioY + 73.f;
    const float pillH = 25.f;
    const float pillGap = 10.f;
    const float pillW = (contentRight - pad - 20.f - pillGap * 3.f) / 4.f;
    float px = pad + 10.f;
    buttons_.push_back({ControlId::OffPassthrough,  {px, pillY, px + pillW, pillY + pillH}}); px += pillW + pillGap;
    buttons_.push_back({ControlId::AutoStartEngine, {px, pillY, px + pillW, pillY + pillH}}); px += pillW + pillGap;
    buttons_.push_back({ControlId::MinimizeToTray,  {px, pillY, px + pillW, pillY + pillH}}); px += pillW + pillGap;
    buttons_.push_back({ControlId::StartAtLogin,    {px, pillY, px + pillW, pillY + pillH}});

    // Paths section (y: 186 .. 332)
    const float pathsTop = 186.f;
    const float rowH = 27.f;
    const float rowGap = 5.f;
    const ControlId browseIds[4] = {
        ControlId::BrowseRvcRoot, ControlId::BrowsePython,
        ControlId::BrowseModel, ControlId::BrowseIndex
    };
    for (int i = 0; i < 4; ++i) {
        const float y = pathsTop + i * (rowH + rowGap);
        const float rightBox = (i == 3) ? contentRight - 82.f : contentRight - 46.f;
        pathValueRects_[i] = {94.f, y, rightBox, y + rowH};
        if (i == 3) {
            buttons_.push_back({ControlId::ClearIndex, {contentRight - 76.f, y, contentRight - 46.f, y + rowH}});
            buttons_.push_back({browseIds[i],          {contentRight - 40.f, y, contentRight, y + rowH}});
        } else {
            buttons_.push_back({browseIds[i],          {contentRight - 40.f, y, contentRight, y + rowH}});
        }
    }
    pathDetailRect_ = {94.f, pathsTop + 4 * (rowH + rowGap) + 1.f, contentRight, pathsTop + 4 * (rowH + rowGap) + 19.f};

    // 3x3 slider grid (y: 336 .. 498)
    const float gridTop = 336.f;
    const float gapX = 12.f;
    const float gapY = 7.f;
    const float cellW = (contentRight - pad - gapX * 2.f) / 3.f;
    const float cellH = 49.f;

    auto addSlider = [&](ControlId id, const wchar_t* label, const wchar_t* unit,
                         double minV, double maxV, double step, double defV,
                         int decimals, bool deferred, const D2D1_RECT_F& card) {
        SliderSpec spec {};
        spec.id = id;
        spec.label = label;
        spec.unit = unit;
        spec.minVal = minV;
        spec.maxVal = maxV;
        spec.step = step;
        spec.defaultVal = defV;
        spec.decimals = decimals;
        spec.deferredWorkerCommit = deferred;
        spec.cardRect = card;
        spec.trackRect = {card.left + 14.f, card.bottom - 16.f, card.right - 14.f, card.bottom - 4.f};
        sliders_.push_back(spec);
    };

    struct GridDef {
        ControlId id;
        const wchar_t* label;
        const wchar_t* unit;
        double minV, maxV, step, defV;
        int dec;
        bool deferred;
    };
    const GridDef grid[9] = {
        {ControlId::SliderPitch,     L"PITCH",     L" st", -24.0,  24.0,  1.0,   12.0, 0, false},
        {ControlId::SliderFormant,   L"FORMANT",   L" st", -12.0,  12.0,  0.01,   0.0, 2, false},
        {ControlId::SliderIndex,     L"INDEX",     L"",      0.0,   1.0,  0.001,  0.0, 3, false},
        {ControlId::SliderRmsMix,    L"RMS MIX",   L"",      0.0,   1.0,  0.001,  0.0, 3, false},
        {ControlId::SliderGate,      L"GATE",      L" dB", -60.0,   0.0,  0.1,  -60.0, 1, false},
        {ControlId::SliderMix,       L"MIX",       L" %",    0.0, 100.0,  0.1,  100.0, 1, false},
        {ControlId::SliderBlock,     L"BLOCK",     L" ms",  20.0, 1000.0, 1.0,  200.0, 0, true},
        {ControlId::SliderCrossfade, L"CROSSFADE", L" ms",  10.0,  100.0, 1.0,   90.0, 0, true},
        {ControlId::SliderContext,   L"CONTEXT",   L" ms", 500.0, 3000.0, 10.0, 2500.0, 0, true},
    };
    for (int i = 0; i < 9; ++i) {
        const int col = i % 3;
        const int row = i / 3;
        const float x = pad + col * (cellW + gapX);
        const float y = gridTop + row * (cellH + gapY);
        addSlider(grid[i].id, grid[i].label, grid[i].unit, grid[i].minV, grid[i].maxV,
                  grid[i].step, grid[i].defV, grid[i].dec, grid[i].deferred, {x, y, x + cellW, y + cellH});
    }

    // Overload & GPU priority row (y: 506 .. 586)
    const float ovTop = 506.f;
    addSlider(ControlId::SliderMaxLatency, L"MAX ACCEPTABLE LATENCY", L" ms",
              rvc::kMinMaxLatencyMs, rvc::kMaxMaxLatencyMs, 10.0, rvc::kDefaultMaxLatencyMs, 0, false,
              {pad, ovTop, contentRight - 188.f, ovTop + 48.f});
    buttons_.push_back({ControlId::ToggleGpuPriority, {contentRight - 176.f, ovTop, contentRight, ovTop + 48.f}});
    gpuStatusRect_   = {pad, ovTop + 51.f, contentRight, ovTop + 67.f};
    latencyHintRect_ = {pad, ovTop + 67.f, contentRight, ovTop + 83.f};

    // Bottom bar (y: 594 .. 638)
    const float botTop = 594.f;
    const float botH = 44.f;
    buttons_.push_back({ControlId::F0Method, {94.f, botTop, 222.f, botTop + botH}});
    addSlider(ControlId::SliderOutputGain, L"OUTPUT", L" dB", -18.0, 12.0, 0.1, 12.0, 1, false,
              {236.f, botTop, contentRight - 188.f, botTop + botH});
    buttons_.push_back({ControlId::ToggleEngine, {contentRight - 176.f, botTop, contentRight, botTop + botH}});
}

bool AppWindow::create(HINSTANCE instance, const bool startMinimized,
                       const bool forceAutoStart, const bool disableAutoStart)
{
    instance_ = instance;
    if (!initDeviceIndependentResources())
        return false;

    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc {};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &AppWindow::staticWndProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(101));
    wc.hIconSm = LoadIconW(instance_, MAKEINTRESOURCEW(101));
    wc.lpszClassName = kWindowClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;

    // Initial DPI from primary monitor (updated immediately once HWND exists).
    HDC screenDc = GetDC(nullptr);
    dpi_ = screenDc ? static_cast<UINT>(GetDeviceCaps(screenDc, LOGPIXELSX)) : 96;
    if (screenDc) ReleaseDC(nullptr, screenDc);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc {0, 0, static_cast<LONG>(std::round(dipToPx(kLogicalWidth))),
             static_cast<LONG>(std::round(dipToPx(kLogicalHeight)))};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi_);
    const int winW = rc.right - rc.left;
    const int winH = rc.bottom - rc.top;

    int posX = CW_USEDEFAULT;
    int posY = CW_USEDEFAULT;
    if (settings_.windowX != kUnsetWindowPos && settings_.windowY != kUnsetWindowPos) {
        POINT pt {settings_.windowX + winW / 2, settings_.windowY + winH / 2};
        HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONULL);
        if (mon != nullptr) {
            posX = settings_.windowX;
            posY = settings_.windowY;
        }
    }

    hwnd_ = CreateWindowExW(0, kWindowClassName, L"GS RVC Realtime", style,
                            posX, posY, winW, winH, nullptr, nullptr, instance_, this);
    if (!hwnd_)
        return false;

    // Dark Windows 11 title bar.
    const BOOL darkMode = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &darkMode, sizeof(darkMode));

    // Re-query exact monitor DPI in case saved position is on a secondary monitor.
    const UINT actualDpi = GetDpiForWindow(hwnd_);
    if (actualDpi != dpi_ && actualDpi > 0) {
        dpi_ = actualDpi;
        RECT adj {0, 0, static_cast<LONG>(std::round(dipToPx(kLogicalWidth))),
                  static_cast<LONG>(std::round(dipToPx(kLogicalHeight)))};
        AdjustWindowRectExForDpi(&adj, style, FALSE, 0, dpi_);
        SetWindowPos(hwnd_, nullptr, 0, 0, adj.right - adj.left, adj.bottom - adj.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    tray_.create(hwnd_);
    refreshDevices();
    syncAllToBackends();
    audio_.start();

    const bool shouldAutoStart = !disableAutoStart && (forceAutoStart || settings_.autoStartEngine);
    if (shouldAutoStart && validateRvcPaths(settings_).empty())
        setEngineEnabled(true);

    if (!startMinimized) {
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
    } else {
        ShowWindow(hwnd_, SW_HIDE);
    }

    updateTimerCadence();
    onTimer();
    return true;
}

void AppWindow::showAndActivate()
{
    if (!hwnd_)
        return;
    if (IsIconic(hwnd_))
        ShowWindow(hwnd_, SW_RESTORE);
    else
        ShowWindow(hwnd_, SW_SHOW);
    SetWindowPos(hwnd_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
    updateTimerCadence();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::hideToTray()
{
    if (!hwnd_)
        return;
    closeInlineEdit(false);
    captureWindowPosition();
    flushSettings(true);
    ShowWindow(hwnd_, SW_HIDE);
    updateTimerCadence();
}

void AppWindow::requestExit()
{
    exiting_ = true;
    closeInlineEdit(false);
    captureWindowPosition();
    flushSettings(true);
    if (hwnd_)
        DestroyWindow(hwnd_);
}

LRESULT CALLBACK AppWindow::staticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    AppWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<AppWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->wndProc(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK AppWindow::inlineEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    auto* self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_RETURN) {
            if (self) self->closeInlineEdit(true);
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            if (self) self->closeInlineEdit(false);
            return 0;
        }
    } else if (msg == WM_KILLFOCUS) {
        if (self) self->closeInlineEdit(true);
        return 0;
    }
    return self && self->oldEditProc_
        ? CallWindowProcW(self->oldEditProc_, hwnd, msg, wParam, lParam)
        : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT AppWindow::wndProc(UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
        tray_.recreate();
        return 0;
    }

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps {};
        BeginPaint(hwnd_, &ps);
        render();
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED && settings_.minimizeToTray) {
            hideToTray();
            return 0;
        }
        if (renderTarget_ && wParam != SIZE_MINIMIZED) {
            const UINT w = LOWORD(lParam);
            const UINT h = HIWORD(lParam);
            if (w > 0 && h > 0)
                renderTarget_->Resize(D2D1::SizeU(w, h));
        }
        return 0;
    case WM_DPICHANGED: {
        closeInlineEdit(false);
        dpi_ = HIWORD(wParam);
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested) {
            SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        discardRenderTarget();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (draggingSlider_ != ControlId::None) {
            draggingSlider_ = ControlId::None;
            if (deferredWorkerDirty_)
                commitDeferredWorkerParams();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    case WM_TIMER:
        if (wParam == kUiTimerId)
            onTimer();
        return 0;
    case WM_MOUSEMOVE:
        onMouseMove(pxToDip(GET_X_LPARAM(lParam)), pxToDip(GET_Y_LPARAM(lParam)));
        return 0;
    case WM_MOUSELEAVE:
        mouseTracked_ = false;
        if (hoveredControl_ != ControlId::None) {
            hoveredControl_ = ControlId::None;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
        onLButtonDown(pxToDip(GET_X_LPARAM(lParam)), pxToDip(GET_Y_LPARAM(lParam)));
        return 0;
    case WM_LBUTTONDBLCLK:
        onLButtonDblClick(pxToDip(GET_X_LPARAM(lParam)), pxToDip(GET_Y_LPARAM(lParam)));
        return 0;
    case WM_LBUTTONUP:
        onLButtonUp();
        return 0;
    case WM_RBUTTONUP:
        onRButtonUp(pxToDip(GET_X_LPARAM(lParam)), pxToDip(GET_Y_LPARAM(lParam)));
        return 0;
    case WM_MOUSEWHEEL: {
        POINT pt {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd_, &pt);
        onMouseWheel(pxToDip(pt.x), pxToDip(pt.y), GET_WHEEL_DELTA_WPARAM(wParam));
        return 0;
    }
    case WM_COMMAND:
        onCommand(LOWORD(wParam));
        return 0;
    case TrayIcon::kTrayCallbackMsg: {
        const UINT event = LOWORD(lParam);
        // Under NOTIFYICON_VERSION_4, a single left-click sends BOTH WM_LBUTTONUP
        // and NIN_SELECT, and a right-click sends BOTH WM_RBUTTONUP and WM_CONTEXTMENU.
        // Handle only the canonical v4 events to prevent double-triggering.
        if (event == NIN_SELECT || event == NIN_KEYSELECT) {
            if (IsWindowVisible(hwnd_) && !IsIconic(hwnd_) && GetForegroundWindow() == hwnd_)
                hideToTray();
            else
                showAndActivate();
        } else if (event == WM_CONTEXTMENU) {
            tray_.showContextMenu(IsWindowVisible(hwnd_) != FALSE && !IsIconic(hwnd_), engineRequested_,
                                  settings_.offPassthrough, settings_.autoStartEngine);
        }
        return 0;
    }
    case kMsgActivateExisting:
        showAndActivate();
        return 0;
    case WM_CLOSE:
        requestExit();
        return 0;
    case WM_DESTROY:
        if (timerId_) {
            KillTimer(hwnd_, timerId_);
            timerId_ = 0;
        }
        captureWindowPosition();
        flushSettings(true);
        tray_.destroy();
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }
}

void AppWindow::updateTimerCadence()
{
    if (!hwnd_)
        return;
    const UINT desired = IsWindowVisible(hwnd_) ? kVisibleTimerMs : kHiddenTimerMs;
    if (desired == currentTimerMs_ && timerId_ != 0)
        return;
    if (timerId_ != 0)
        KillTimer(hwnd_, timerId_);
    timerId_ = SetTimer(hwnd_, kUiTimerId, desired, nullptr);
    currentTimerMs_ = desired;
}

void AppWindow::onTimer()
{
    const auto now = std::chrono::steady_clock::now();
    if (deferredWorkerDirty_ && draggingSlider_ == ControlId::None && now >= deferredWorkerDue_) {
        commitDeferredWorkerParams();
    }
    flushSettings(false);

    if (audio_.consumeDeviceListChanged())
        refreshDevices();

    const float prevInMeter = smoothInMeter_;
    const float prevOutMeter = smoothOutMeter_;
    lastAudioTelemetry_ = audio_.telemetry();

    // Smooth peak meter decay for natural visual response.
    const float inTarget = linearPeakToMeter(lastAudioTelemetry_.inputPeak);
    const float outTarget = linearPeakToMeter(lastAudioTelemetry_.outputPeak);
    smoothInMeter_ = inTarget > smoothInMeter_ ? inTarget : smoothInMeter_ * 0.84f;
    smoothOutMeter_ = outTarget > smoothOutMeter_ ? outTarget : smoothOutMeter_ * 0.84f;
    if (smoothInMeter_ < 0.004f) smoothInMeter_ = 0.0f;
    if (smoothOutMeter_ < 0.004f) smoothOutMeter_ = 0.0f;

    const int wStatus = worker_.status();
    const int inferInt = static_cast<int>(std::round(worker_.inferMs()));
    const int ageInt = static_cast<int>(std::round(worker_.audioAgeMs()));
    const int dropInt = static_cast<int>(std::round(worker_.droppedBlocks()));
    const TrayVisualState tState = toTrayState(wStatus, !validationMessage_.empty());
    std::wstring tip = L"GS RVC Realtime - ";
    if (!validationMessage_.empty()) {
        tip += L"Config Error";
    } else if (wStatus == rvc::kStatusReady) {
        wchar_t extra[96] {};
        swprintf_s(extra, L"Ready (%d ms infer / %d ms age)", inferInt, ageInt);
        tip += extra;
    } else {
        tip += statusLabel(wStatus);
    }
    tray_.update(tState, tip);

    if (IsWindowVisible(hwnd_)) {
        const std::string wText = worker_.statusText();
        const std::string gText = worker_.gpuPriorityText();
        const bool visualDirty =
            std::abs(smoothInMeter_ - prevInMeter) > 0.002f
            || std::abs(smoothOutMeter_ - prevOutMeter) > 0.002f
            || wStatus != lastRenderedWorkerStatus_
            || inferInt != lastRenderedInferMs_
            || ageInt != lastRenderedAgeMs_
            || dropInt != lastRenderedDrop_
            || wText != lastRenderedWorkerText_
            || gText != lastRenderedGpuText_
            || lastAudioTelemetry_.active != lastRenderedAudioActive_
            || lastAudioTelemetry_.statusText != lastRenderedAudioText_;
        if (visualDirty) {
            lastRenderedWorkerStatus_ = wStatus;
            lastRenderedInferMs_ = inferInt;
            lastRenderedAgeMs_ = ageInt;
            lastRenderedDrop_ = dropInt;
            lastRenderedWorkerText_ = wText;
            lastRenderedGpuText_ = gText;
            lastRenderedAudioActive_ = lastAudioTelemetry_.active;
            lastRenderedAudioText_ = lastAudioTelemetry_.statusText;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

void AppWindow::render()
{
    if (!ensureRenderTarget())
        return;

    const D2D1_SIZE_F rtSize = renderTarget_->GetSize();
    const float sx = rtSize.width / kLogicalWidth;
    const float sy = rtSize.height / kLogicalHeight;
    uiScale_ = std::min(1.0f, std::min(sx, sy));

    renderTarget_->BeginDraw();
    renderTarget_->SetTransform(D2D1::Matrix3x2F::Scale(uiScale_, uiScale_));
    renderTarget_->Clear(kColBg);

    drawHeader();
    drawAudioCard();
    drawPathsSection();
    drawSliders();
    drawOverloadSection();
    drawBottomBar();

    renderTarget_->SetTransform(D2D1::Matrix3x2F::Identity());
    const HRESULT hr = renderTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET)
        discardRenderTarget();
}

void AppWindow::drawHeader()
{
    const D2D1_RECT_F hdr {0.f, 0.f, kLogicalWidth, 62.f};
    brush_->SetColor(kColHeader);
    renderTarget_->FillRectangle(hdr, brush_);

    brush_->SetColor(kColHeaderInk);
    renderTarget_->DrawTextW(L"GS RVC REALTIME", 15, fontTitle_, {22.f, 4.f, 420.f, 38.f}, brush_);

    brush_->SetColor(kColHeaderMute);
    const std::wstring sub = L"STANDALONE VOICE CONVERSION  /  WASAPI + CUDA BRIDGE";
    renderTarget_->DrawTextW(sub.c_str(), static_cast<UINT32>(sub.size()), fontSub_,
                             {24.f, 36.f, 460.f, 56.f}, brush_);

    const int st = worker_.status();
    const wchar_t* stText = validationMessage_.empty() ? statusLabel(st) : L"CONFIG ERROR";
    D2D1_COLOR_F dotCol = kColHeaderMute;
    if (!validationMessage_.empty() || st == rvc::kStatusError) dotCol = kColToggleRed;
    else if (st == rvc::kStatusReady) dotCol = kColAccent;
    else if (st == rvc::kStatusLoading || st == rvc::kStatusStarting) dotCol = kColAmber;

    brush_->SetColor(dotCol);
    renderTarget_->FillEllipse(D2D1::Ellipse({kLogicalWidth - 22.f - 5.f, 21.f}, 5.f, 5.f), brush_);

    brush_->SetColor(st == rvc::kStatusReady ? kColAccent
                     : (!validationMessage_.empty() || st == rvc::kStatusError ? kColToggleRed : kColHeaderInk));
    renderTarget_->DrawTextW(stText, static_cast<UINT32>(wcslen(stText)), fontStatus_,
                             {460.f, 9.f, kLogicalWidth - 38.f, 33.f}, brush_);

    wchar_t perf[96] {};
    swprintf_s(perf, L"%.0f infer / %.0f age ms / %.0f drop",
               worker_.inferMs(), worker_.audioAgeMs(), worker_.droppedBlocks());
    brush_->SetColor(kColHeaderMute);
    fontSub_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    renderTarget_->DrawTextW(perf, static_cast<UINT32>(wcslen(perf)), fontSub_,
                             {480.f, 34.f, kLogicalWidth - 22.f, 56.f}, brush_);
    fontSub_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}

void AppWindow::drawLevelMeter(const D2D1_RECT_F& rect, const float level)
{
    brush_->SetColor(kColTrack);
    renderTarget_->FillRoundedRectangle(roundedRect(rect, 3.f), brush_);

    const float clamped = std::clamp(level, 0.0f, 1.0f);
    if (clamped > 0.005f) {
        const float w = (rect.right - rect.left) * clamped;
        D2D1_COLOR_F col = kColGreen;
        if (clamped > 0.90f) col = kColToggleRed;
        else if (clamped > 0.72f) col = kColAmber;
        brush_->SetColor(col);
        renderTarget_->FillRoundedRectangle(
            roundedRect({rect.left, rect.top, rect.left + w, rect.bottom}, 3.f), brush_);
    }

    brush_->SetColor(kColBorder);
    renderTarget_->DrawRoundedRectangle(roundedRect(rect, 3.f), brush_, 1.f);
}

void AppWindow::drawPillToggle(const D2D1_RECT_F& rect, const wchar_t* label,
                               const bool on, const bool hovered, const bool accentRed)
{
    D2D1_COLOR_F fill = hovered ? kColPanelHover : kColTrack;
    if (on) {
        if (accentRed)
            fill = hovered ? kColToggleRedH : kColToggleRed;
        else
            fill = hovered ? kColAccentHov : kColAccent;
    }
    brush_->SetColor(fill);
    renderTarget_->FillRoundedRectangle(roundedRect(rect, 4.f), brush_);

    brush_->SetColor(on ? fill : kColBorder);
    renderTarget_->DrawRoundedRectangle(roundedRect(rect, 4.f), brush_, 1.f);

    brush_->SetColor(on ? kColText : kColMuted);
    renderTarget_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fontPill_, rect, brush_);
}

void AppWindow::drawAudioCard()
{
    const D2D1_RECT_F card {22.f, 72.f, kLogicalWidth - 22.f, 178.f};
    brush_->SetColor(kColPanel);
    renderTarget_->FillRoundedRectangle(roundedRect(card, 6.f), brush_);
    brush_->SetColor(kColBorder);
    renderTarget_->DrawRoundedRectangle(roundedRect(card, 6.f), brush_, 1.f);

    // Labels
    brush_->SetColor(kColMuted);
    renderTarget_->DrawTextW(L"INPUT", 5, fontLabel_, {34.f, 80.f, 86.f, 106.f}, brush_);
    renderTarget_->DrawTextW(L"OUTPUT", 6, fontLabel_, {34.f, 112.f, 86.f, 138.f}, brush_);

    auto drawSelector = [&](ControlId id, const std::wstring& text) {
        for (const auto& b : buttons_) {
            if (b.id != id) continue;
            const bool hov = (hoveredControl_ == id);
            brush_->SetColor(hov ? kColPanelHover : kColTrack);
            renderTarget_->FillRoundedRectangle(roundedRect(b.rect, 4.f), brush_);
            brush_->SetColor(hov ? kColAccent : kColBorder);
            renderTarget_->DrawRoundedRectangle(roundedRect(b.rect, 4.f), brush_, 1.f);

            brush_->SetColor(kColText);
            D2D1_RECT_F textRect {b.rect.left + 10.f, b.rect.top, b.rect.right - 26.f, b.rect.bottom};
            renderTarget_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), fontPath_, textRect, brush_);

            // Crisp vector dropdown chevron
            const float cx = b.rect.right - 14.f;
            const float cy = (b.rect.top + b.rect.bottom) * 0.5f;
            brush_->SetColor(kColMuted);
            renderTarget_->DrawLine({cx - 4.f, cy - 2.f}, {cx, cy + 2.5f}, brush_, 1.5f);
            renderTarget_->DrawLine({cx, cy + 2.5f}, {cx + 4.f, cy - 2.f}, brush_, 1.5f);
            break;
        }
    };

    drawSelector(ControlId::InputDevice, displayInputName());
    drawSelector(ControlId::OutputDevice, displayOutputName());

    drawLevelMeter(inputMeterRect_, smoothInMeter_);
    drawLevelMeter(outputMeterRect_, smoothOutMeter_);

    // Refresh button
    for (const auto& b : buttons_) {
        if (b.id == ControlId::RefreshDevices) {
            const bool hov = (hoveredControl_ == ControlId::RefreshDevices);
            brush_->SetColor(hov ? kColPanelHover : kColTrack);
            renderTarget_->FillRoundedRectangle(roundedRect(b.rect, 4.f), brush_);
            brush_->SetColor(hov ? kColAccent : kColBorder);
            renderTarget_->DrawRoundedRectangle(roundedRect(b.rect, 4.f), brush_, 1.f);
            brush_->SetColor(kColText);
            renderTarget_->DrawTextW(L"REFRESH", 7, fontPill_, b.rect, brush_);
        } else if (b.id == ControlId::OffPassthrough) {
            drawPillToggle(b.rect, settings_.offPassthrough ? L"OFF: PASSTHROUGH" : L"OFF: MUTE (FREE MIC)",
                           settings_.offPassthrough, hoveredControl_ == b.id);
        } else if (b.id == ControlId::AutoStartEngine) {
            drawPillToggle(b.rect, settings_.autoStartEngine ? L"AUTO-START: ON" : L"AUTO-START: OFF",
                           settings_.autoStartEngine, hoveredControl_ == b.id);
        } else if (b.id == ControlId::MinimizeToTray) {
            drawPillToggle(b.rect, settings_.minimizeToTray ? L"MIN TO TRAY: ON" : L"MIN TO TRAY: OFF",
                           settings_.minimizeToTray, hoveredControl_ == b.id);
        } else if (b.id == ControlId::StartAtLogin) {
            drawPillToggle(b.rect, settings_.startAtLogin ? L"START AT LOGIN: ON" : L"START AT LOGIN: OFF",
                           settings_.startAtLogin, hoveredControl_ == b.id);
        }
    }

    // Compact audio status next to output meter
    D2D1_COLOR_F stCol = kColMuted;
    if (lastAudioTelemetry_.loopbackWarning) stCol = kColRedText;
    else if (lastAudioTelemetry_.active) stCol = kColGreen;
    else if (lastAudioTelemetry_.statusText.find(L"failed") != std::wstring::npos
             || lastAudioTelemetry_.statusText.find(L"unavailable") != std::wstring::npos)
        stCol = kColAmber;

    brush_->SetColor(stCol);
    const std::wstring shortAudio = lastAudioTelemetry_.active && !lastAudioTelemetry_.loopbackWarning
        ? (std::to_wstring(lastAudioTelemetry_.sampleRate / 1000) + L"k LIVE")
        : (lastAudioTelemetry_.loopbackWarning ? L"LOOPBACK!" : L"IDLE");
    renderTarget_->DrawTextW(shortAudio.c_str(), static_cast<UINT32>(shortAudio.size()),
                             fontPill_, audioStatusRect_, brush_);
}

void AppWindow::drawPathsSection()
{
    const wchar_t* labels[4] = {L"RVC ROOT", L"PYTHON", L"MODEL", L"INDEX"};
    const std::wstring values[4] = {
        utf8ToWide(settings_.rvcRoot),
        utf8ToWide(settings_.pythonPath),
        filePartWide(settings_.modelPath),
        filePartWide(settings_.indexPath)
    };

    for (int i = 0; i < 4; ++i) {
        const auto& r = pathValueRects_[i];
        brush_->SetColor(kColMuted);
        renderTarget_->DrawTextW(labels[i], static_cast<UINT32>(wcslen(labels[i])),
                                 fontLabel_, {22.f, r.top, 90.f, r.bottom}, brush_);

        brush_->SetColor(kColPanel);
        renderTarget_->FillRoundedRectangle(roundedRect(r, 4.f), brush_);

        const bool empty = values[i].empty();
        brush_->SetColor(empty ? kColMuted : kColText);
        const std::wstring shown = empty ? (i == 3 ? L"(Optional)" : L"(Not selected)") : values[i];
        renderTarget_->DrawTextW(shown.c_str(), static_cast<UINT32>(shown.size()), fontPath_,
                                 {r.left + 10.f, r.top, r.right - 8.f, r.bottom}, brush_);
    }

    for (const auto& b : buttons_) {
        if (b.id == ControlId::BrowseRvcRoot || b.id == ControlId::BrowsePython
            || b.id == ControlId::BrowseModel || b.id == ControlId::BrowseIndex) {
            const bool hov = (hoveredControl_ == b.id);
            brush_->SetColor(hov ? kColAccentHov : kColAccent);
            renderTarget_->FillRoundedRectangle(roundedRect(b.rect, 4.f), brush_);
            brush_->SetColor(kColText);
            renderTarget_->DrawTextW(L"...", 3, fontValueCenter_, b.rect, brush_);
        } else if (b.id == ControlId::ClearIndex) {
            const bool hov = (hoveredControl_ == b.id);
            brush_->SetColor(hov ? kColPanelHover : kColPanel);
            renderTarget_->FillRoundedRectangle(roundedRect(b.rect, 4.f), brush_);
            brush_->SetColor(kColBorder);
            renderTarget_->DrawRoundedRectangle(roundedRect(b.rect, 4.f), brush_, 1.f);
            brush_->SetColor(kColMuted);
            renderTarget_->DrawTextW(L"\u00D7", 1, fontValueCenter_, b.rect, brush_);
        }
    }

    // Status detail line (shows validation error, audio warning, or worker status)
    std::wstring detail;
    D2D1_COLOR_F detailCol = kColAmber;
    if (!validationMessage_.empty()) {
        detail = utf8ToWide(validationMessage_);
        detailCol = kColRedText;
    } else if (lastAudioTelemetry_.loopbackWarning) {
        detail = lastAudioTelemetry_.statusText;
        detailCol = kColRedText;
    } else if (!lastAudioTelemetry_.active && (engineRequested_ || settings_.offPassthrough)) {
        detail = lastAudioTelemetry_.statusText;
        detailCol = kColAmber;
    } else {
        detail = utf8ToWide(worker_.statusText());
        if (lastAudioTelemetry_.active)
            detail += L"  |  " + lastAudioTelemetry_.statusText;
        detailCol = worker_.status() == rvc::kStatusReady ? kColGreen
            : (worker_.status() == rvc::kStatusError ? kColRedText : kColAmber);
    }
    brush_->SetColor(detailCol);
    renderTarget_->DrawTextW(detail.c_str(), static_cast<UINT32>(detail.size()), fontSub_,
                             pathDetailRect_, brush_);
}

void AppWindow::drawSliders()
{
    for (const auto& s : sliders_) {
        const bool active = (draggingSlider_ == s.id);
        const bool hovered = (hoveredControl_ == s.id);

        brush_->SetColor(hovered || active ? kColPanelHover : kColPanel);
        renderTarget_->FillRoundedRectangle(roundedRect(s.cardRect, 5.f), brush_);
        if (active) {
            brush_->SetColor(kColAccent);
            renderTarget_->DrawRoundedRectangle(roundedRect(s.cardRect, 5.f), brush_, 1.f);
        }

        // Top label
        brush_->SetColor(kColMuted);
        fontLabel_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        renderTarget_->DrawTextW(s.label, static_cast<UINT32>(wcslen(s.label)), fontLabel_,
                                 {s.cardRect.left + 8.f, s.cardRect.top + 2.f,
                                  s.cardRect.right - 8.f, s.cardRect.top + 16.f}, brush_);
        fontLabel_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

        // Value text
        const double val = getSliderValue(s.id);
        const std::wstring valText = formatSliderValue(s, val);
        if (inlineEditControl_ != s.id) {
            brush_->SetColor(kColText);
            renderTarget_->DrawTextW(valText.c_str(), static_cast<UINT32>(valText.size()), fontValueCenter_,
                                     {s.cardRect.left + 8.f, s.cardRect.top + 14.f,
                                      s.cardRect.right - 8.f, s.cardRect.top + 32.f}, brush_);
        }

        // Track
        const float midY = (s.trackRect.top + s.trackRect.bottom) * 0.5f;
        const float norm = static_cast<float>(std::clamp((val - s.minVal) / (s.maxVal - s.minVal), 0.0, 1.0));
        const float thumbX = s.trackRect.left + norm * (s.trackRect.right - s.trackRect.left);

        brush_->SetColor(kColTrack);
        renderTarget_->FillRoundedRectangle(
            roundedRect({s.trackRect.left, midY - 2.5f, s.trackRect.right, midY + 2.5f}, 2.5f), brush_);

        brush_->SetColor(kColAccent);
        renderTarget_->FillRoundedRectangle(
            roundedRect({s.trackRect.left, midY - 2.5f, thumbX, midY + 2.5f}, 2.5f), brush_);

        // Thumb
        brush_->SetColor(active || hovered ? kColAccentHov : kColAccent);
        renderTarget_->FillEllipse(D2D1::Ellipse({thumbX, midY}, active ? 7.f : 6.f, active ? 7.f : 6.f), brush_);
        brush_->SetColor(kColText);
        renderTarget_->FillEllipse(D2D1::Ellipse({thumbX, midY}, 2.2f, 2.2f), brush_);
    }
}

void AppWindow::drawOverloadSection()
{
    for (const auto& b : buttons_) {
        if (b.id != ControlId::ToggleGpuPriority)
            continue;
        const bool hov = (hoveredControl_ == b.id);
        brush_->SetColor(kColPanel);
        renderTarget_->FillRoundedRectangle(roundedRect(b.rect, 5.f), brush_);

        brush_->SetColor(kColMuted);
        fontLabel_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        renderTarget_->DrawTextW(L"GPU PRIORITY", 12, fontLabel_,
                                 {b.rect.left, b.rect.top + 2.f, b.rect.right, b.rect.top + 20.f}, brush_);
        fontLabel_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

        const D2D1_RECT_F inner {b.rect.left + 10.f, b.rect.top + 20.f, b.rect.right - 10.f, b.rect.bottom - 5.f};
        drawPillToggle(inner, settings_.gpuPriority ? L"ON" : L"OFF", settings_.gpuPriority, hov, true);
    }

    const std::wstring gpuText = utf8ToWide(worker_.gpuPriorityText());
    brush_->SetColor(kColMuted);
    renderTarget_->DrawTextW(gpuText.c_str(), static_cast<UINT32>(gpuText.size()), fontSub_,
                             gpuStatusRect_, brush_);

    std::wstring hint;
    D2D1_COLOR_F hintCol = kColAmber;
    if (settingsSaveFailed_) {
        hint = L"Could not save settings.ini; check %LOCALAPPDATA%\\GS RVC Realtime permissions";
        hintCol = kColRedText;
    } else if (settings_.maxLatencyMs < settings_.blockMs * 2.0) {
        hint = L"Latency budget is tight relative to BLOCK: audio may be dropped; lower BLOCK or raise budget";
        hintCol = kColRedText;
    } else {
        hint = L"Latency budget covers plugin queues + inference; right-click slider to reset, double-click to type value";
        hintCol = kColAmber;
    }
    brush_->SetColor(hintCol);
    renderTarget_->DrawTextW(hint.c_str(), static_cast<UINT32>(hint.size()), fontSub_,
                             latencyHintRect_, brush_);
}

void AppWindow::drawBottomBar()
{
    brush_->SetColor(kColMuted);
    renderTarget_->DrawTextW(L"F0 METHOD", 9, fontLabel_, {22.f, 594.f, 92.f, 638.f}, brush_);

    for (const auto& b : buttons_) {
        if (b.id == ControlId::F0Method) {
            const bool hov = (hoveredControl_ == b.id);
            brush_->SetColor(hov ? kColPanelHover : kColPanel);
            renderTarget_->FillRoundedRectangle(roundedRect(b.rect, 5.f), brush_);
            brush_->SetColor(hov ? kColAccent : kColBorder);
            renderTarget_->DrawRoundedRectangle(roundedRect(b.rect, 5.f), brush_, 1.f);
            brush_->SetColor(kColText);
            const wchar_t* name = f0MethodName(settings_.f0Method);
            renderTarget_->DrawTextW(name, static_cast<UINT32>(wcslen(name)), fontValueCenter_, b.rect, brush_);
        } else if (b.id == ControlId::ToggleEngine) {
            const bool hov = (hoveredControl_ == b.id);
            const bool on = engineRequested_;
            D2D1_COLOR_F fill = on ? (hov ? kColToggleRedH : kColToggleRed)
                                   : (hov ? kColPanelHover : kColPanel);
            brush_->SetColor(fill);
            renderTarget_->FillRoundedRectangle(roundedRect(b.rect, 6.f), brush_);
            brush_->SetColor(on ? fill : kColAccent);
            renderTarget_->DrawRoundedRectangle(roundedRect(b.rect, 6.f), brush_, 1.5f);

            const wchar_t* label = on ? L"ENGINE  ON" : L"ENGINE  OFF";
            brush_->SetColor(kColText);
            renderTarget_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fontButton_, b.rect, brush_);
        }
    }
}

AppWindow::SliderSpec* AppWindow::findSlider(const ControlId id)
{
    for (auto& s : sliders_) {
        if (s.id == id)
            return &s;
    }
    return nullptr;
}

AppWindow::SliderSpec* AppWindow::hitTestSlider(const float x, const float y)
{
    for (auto& s : sliders_) {
        if (rectContains(s.cardRect, x, y))
            return &s;
    }
    return nullptr;
}

AppWindow::ControlId AppWindow::hitTestControl(const float x, const float y)
{
    for (const auto& b : buttons_) {
        if (rectContains(b.rect, x, y))
            return b.id;
    }
    if (auto* s = hitTestSlider(x, y))
        return s->id;
    return ControlId::None;
}

double AppWindow::getSliderValue(const ControlId id) const
{
    switch (id) {
    case ControlId::SliderPitch:      return settings_.pitch;
    case ControlId::SliderFormant:    return settings_.formant;
    case ControlId::SliderIndex:      return settings_.indexRate;
    case ControlId::SliderRmsMix:     return settings_.rmsMix;
    case ControlId::SliderGate:       return settings_.threshold;
    case ControlId::SliderMix:        return settings_.mix;
    case ControlId::SliderBlock:      return settings_.blockMs;
    case ControlId::SliderCrossfade:  return settings_.crossfadeMs;
    case ControlId::SliderContext:    return settings_.contextMs;
    case ControlId::SliderMaxLatency: return settings_.maxLatencyMs;
    case ControlId::SliderOutputGain: return settings_.outputGain;
    default: return 0.0;
    }
}

void AppWindow::setSliderValue(const ControlId id, double value, const bool immediateWorkerCommit)
{
    auto* spec = findSlider(id);
    if (!spec)
        return;
    value = std::clamp(value, spec->minVal, spec->maxVal);
    if (spec->step > 0.0)
        value = std::round((value - spec->minVal) / spec->step) * spec->step + spec->minVal;
    value = std::clamp(value, spec->minVal, spec->maxVal);

    switch (id) {
    case ControlId::SliderPitch:
        settings_.pitch = value;
        worker_.setParameter(rvc::kParamPitch, static_cast<float>(value));
        break;
    case ControlId::SliderFormant:
        settings_.formant = value;
        worker_.setParameter(rvc::kParamFormant, static_cast<float>(value));
        break;
    case ControlId::SliderIndex:
        settings_.indexRate = value;
        worker_.setParameter(rvc::kParamIndexRate, static_cast<float>(value));
        break;
    case ControlId::SliderRmsMix:
        settings_.rmsMix = value;
        worker_.setParameter(rvc::kParamRmsMix, static_cast<float>(value));
        break;
    case ControlId::SliderGate:
        settings_.threshold = value;
        worker_.setParameter(rvc::kParamThreshold, static_cast<float>(value));
        break;
    case ControlId::SliderMix:
        settings_.mix = value;
        audio_.setDryWetPercent(static_cast<float>(value));
        worker_.setParameter(rvc::kParamDryWet, static_cast<float>(value / 100.0));
        break;
    case ControlId::SliderBlock:
        settings_.blockMs = value;
        if (immediateWorkerCommit)
            worker_.setParameter(rvc::kParamBlockMs, static_cast<float>(value));
        else {
            deferredWorkerDirty_ = true;
            deferredWorkerDue_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
        }
        break;
    case ControlId::SliderCrossfade:
        settings_.crossfadeMs = value;
        if (immediateWorkerCommit)
            worker_.setParameter(rvc::kParamCrossfadeMs, static_cast<float>(value));
        else {
            deferredWorkerDirty_ = true;
            deferredWorkerDue_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
        }
        break;
    case ControlId::SliderContext:
        settings_.contextMs = value;
        if (immediateWorkerCommit)
            worker_.setParameter(rvc::kParamExtraMs, static_cast<float>(value));
        else {
            deferredWorkerDirty_ = true;
            deferredWorkerDue_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
        }
        break;
    case ControlId::SliderMaxLatency:
        settings_.maxLatencyMs = value;
        worker_.setParameter(rvc::kParamMaxLatencyMs, static_cast<float>(value));
        break;
    case ControlId::SliderOutputGain:
        settings_.outputGain = value;
        audio_.setOutputGainDb(static_cast<float>(value));
        worker_.setParameter(rvc::kParamOutputGain, static_cast<float>(value));
        break;
    default:
        return;
    }

    markSettingsDirty();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

std::wstring AppWindow::formatSliderValue(const SliderSpec& spec, const double val) const
{
    wchar_t buf[64] {};
    if (spec.decimals == 0)
        swprintf_s(buf, L"%.0f%ls", val, spec.unit);
    else if (spec.decimals == 1)
        swprintf_s(buf, L"%.1f%ls", val, spec.unit);
    else if (spec.decimals == 2)
        swprintf_s(buf, L"%.2f%ls", val, spec.unit);
    else
        swprintf_s(buf, L"%.3f%ls", val, spec.unit);
    return buf;
}

void AppWindow::onMouseMove(const float x, const float y)
{
    if (!mouseTracked_) {
        TRACKMOUSEEVENT tme {sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&tme);
        mouseTracked_ = true;
    }

    if (draggingSlider_ != ControlId::None) {
        if (auto* s = findSlider(draggingSlider_)) {
            const float norm = std::clamp((x - s->trackRect.left) / std::max(1.f, s->trackRect.right - s->trackRect.left),
                                          0.0f, 1.0f);
            setSliderValue(s->id, s->minVal + norm * (s->maxVal - s->minVal), !s->deferredWorkerCommit);
        }
        return;
    }

    const ControlId hit = hitTestControl(x, y);
    if (hit != hoveredControl_) {
        hoveredControl_ = hit;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void AppWindow::onLButtonDown(const float x, const float y)
{
    closeInlineEdit(true);

    if (auto* s = hitTestSlider(x, y)) {
        // Clicking the track jumps & drags immediately; clicking the value text area above
        // avoids accidental jumps when double-clicking to type an exact number.
        if (y >= s->trackRect.top - 8.f) {
            preClickSlider_ = s->id;
            preClickValue_ = getSliderValue(s->id);
            draggingSlider_ = s->id;
            SetCapture(hwnd_);
            const float norm = std::clamp((x - s->trackRect.left) / std::max(1.f, s->trackRect.right - s->trackRect.left),
                                          0.0f, 1.0f);
            setSliderValue(s->id, s->minVal + norm * (s->maxVal - s->minVal), !s->deferredWorkerCommit);
        } else {
            preClickSlider_ = ControlId::None;
        }
        return;
    }

    for (const auto& b : buttons_) {
        if (!rectContains(b.rect, x, y))
            continue;
        switch (b.id) {
        case ControlId::InputDevice:
            showDeviceMenu(true, b.rect);
            return;
        case ControlId::OutputDevice:
            showDeviceMenu(false, b.rect);
            return;
        case ControlId::RefreshDevices:
            refreshDevices();
            audio_.requestReconnect();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        case ControlId::OffPassthrough:
            settings_.offPassthrough = !settings_.offPassthrough;
            audio_.setOffPassthrough(settings_.offPassthrough);
            markSettingsDirty();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        case ControlId::AutoStartEngine:
            settings_.autoStartEngine = !settings_.autoStartEngine;
            markSettingsDirty();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        case ControlId::MinimizeToTray:
            settings_.minimizeToTray = !settings_.minimizeToTray;
            markSettingsDirty();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        case ControlId::StartAtLogin: {
            const bool next = !settings_.startAtLogin;
            if (setStartAtLoginEnabled(next))
                settings_.startAtLogin = next;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        case ControlId::BrowseRvcRoot:
            pickRvcRoot();
            return;
        case ControlId::BrowsePython:
            pickPython();
            return;
        case ControlId::BrowseModel:
            pickModel();
            return;
        case ControlId::BrowseIndex:
            pickIndex();
            return;
        case ControlId::ClearIndex:
            clearIndex();
            return;
        case ControlId::ToggleGpuPriority:
            settings_.gpuPriority = !settings_.gpuPriority;
            worker_.setParameter(rvc::kParamGpuPriority, settings_.gpuPriority ? 1.0f : 0.0f);
            markSettingsDirty();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        case ControlId::F0Method:
            showF0Menu(b.rect);
            return;
        case ControlId::ToggleEngine:
            setEngineEnabled(!engineRequested_);
            return;
        default:
            return;
        }
    }
}

void AppWindow::onLButtonDblClick(const float x, const float y)
{
    if (auto* s = hitTestSlider(x, y)) {
        if (draggingSlider_ != ControlId::None) {
            draggingSlider_ = ControlId::None;
            ReleaseCapture();
        }
        // Restore the pre-click value so double-clicking to type never jumps the slider.
        if (preClickSlider_ == s->id) {
            setSliderValue(s->id, preClickValue_, !s->deferredWorkerCommit);
            preClickSlider_ = ControlId::None;
        }
        openInlineEdit(*s);
    }
}

void AppWindow::onLButtonUp()
{
    if (draggingSlider_ != ControlId::None) {
        draggingSlider_ = ControlId::None;
        ReleaseCapture();
        if (deferredWorkerDirty_)
            commitDeferredWorkerParams();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void AppWindow::onRButtonUp(const float x, const float y)
{
    if (auto* s = hitTestSlider(x, y)) {
        setSliderValue(s->id, s->defaultVal, true);
        if (deferredWorkerDirty_)
            commitDeferredWorkerParams();
    }
}

void AppWindow::onMouseWheel(const float x, const float y, const short delta)
{
    if (auto* s = hitTestSlider(x, y)) {
        const double notches = static_cast<double>(delta) / WHEEL_DELTA;
        double fineStep = s->step;
        if (s->id == ControlId::SliderIndex || s->id == ControlId::SliderRmsMix)
            fineStep = 0.05;
        else if (s->id == ControlId::SliderFormant)
            fineStep = 0.1;
        else if (s->id == ControlId::SliderGate || s->id == ControlId::SliderMix
                 || s->id == ControlId::SliderOutputGain)
            fineStep = 1.0;
        else if (s->id == ControlId::SliderBlock || s->id == ControlId::SliderCrossfade)
            fineStep = 10.0;
        else if (s->id == ControlId::SliderContext || s->id == ControlId::SliderMaxLatency)
            fineStep = 50.0;
        setSliderValue(s->id, getSliderValue(s->id) + notches * fineStep, !s->deferredWorkerCommit);
    }
}

void AppWindow::onCommand(const UINT cmdId)
{
    switch (cmdId) {
    case TrayIcon::kMenuOpen:
        if (IsWindowVisible(hwnd_))
            hideToTray();
        else
            showAndActivate();
        break;
    case TrayIcon::kMenuToggleEngine:
        setEngineEnabled(!engineRequested_);
        break;
    case TrayIcon::kMenuTogglePassthrough:
        settings_.offPassthrough = !settings_.offPassthrough;
        audio_.setOffPassthrough(settings_.offPassthrough);
        markSettingsDirty();
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case TrayIcon::kMenuToggleAutoStart:
        settings_.autoStartEngine = !settings_.autoStartEngine;
        markSettingsDirty();
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case TrayIcon::kMenuExit:
        requestExit();
        break;
    default:
        break;
    }
}

void AppWindow::openInlineEdit(const SliderSpec& spec)
{
    closeInlineEdit(false);
    inlineEditControl_ = spec.id;

    const int x = static_cast<int>(std::round(dipToPx(spec.cardRect.left + 26.f)));
    const int y = static_cast<int>(std::round(dipToPx(spec.cardRect.top + 16.f)));
    const int w = static_cast<int>(std::round(dipToPx(spec.cardRect.right - spec.cardRect.left - 52.f)));
    const int h = static_cast<int>(std::round(dipToPx(22.f)));

    wchar_t initial[64] {};
    const double val = getSliderValue(spec.id);
    if (spec.decimals == 0) swprintf_s(initial, L"%.0f", val);
    else if (spec.decimals == 1) swprintf_s(initial, L"%.1f", val);
    else if (spec.decimals == 2) swprintf_s(initial, L"%.2f", val);
    else swprintf_s(initial, L"%.3f", val);

    inlineEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", initial,
                                  WS_CHILD | WS_VISIBLE | ES_CENTER | ES_AUTOHSCROLL,
                                  x, y, w, h, hwnd_, nullptr, instance_, nullptr);
    if (!inlineEdit_) {
        inlineEditControl_ = ControlId::None;
        return;
    }

    if (inlineEditFont_) DeleteObject(inlineEditFont_);
    inlineEditFont_ = CreateFontW(-static_cast<int>(std::round(dipToPx(13.f))), 0, 0, 0,
                                  FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH, L"Segoe UI");
    if (inlineEditFont_)
        SendMessageW(inlineEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(inlineEditFont_), TRUE);

    SetWindowLongPtrW(inlineEdit_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    oldEditProc_ = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(inlineEdit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&AppWindow::inlineEditProc)));
    SetFocus(inlineEdit_);
    SendMessageW(inlineEdit_, EM_SETSEL, 0, -1);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::closeInlineEdit(const bool commit)
{
    if (!inlineEdit_)
        return;
    HWND edit = inlineEdit_;
    const ControlId id = inlineEditControl_;
    inlineEdit_ = nullptr;
    inlineEditControl_ = ControlId::None;

    if (commit) {
        wchar_t buf[64] {};
        GetWindowTextW(edit, buf, 64);
        wchar_t* endPtr = nullptr;
        const double parsed = wcstod(buf, &endPtr);
        if (endPtr != buf && std::isfinite(parsed))
            setSliderValue(id, parsed, true);
    }

    SetWindowLongPtrW(edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(oldEditProc_));
    oldEditProc_ = nullptr;
    DestroyWindow(edit);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::refreshDevices()
{
    inputDevices_ = WasapiEngine::enumerateInputDevices();
    outputDevices_ = WasapiEngine::enumerateOutputDevices();

    // If first-run migration only had a device name hint (e.g. "CABLE Input"), bind its ID.
    auto bindHint = [](std::wstring& id, std::wstring& name, const std::vector<AudioDeviceInfo>& list) {
        if (!id.empty() || name.empty())
            return;
        std::wstring hintLow = name;
        std::transform(hintLow.begin(), hintLow.end(), hintLow.begin(), ::towlower);
        for (const auto& d : list) {
            if (d.id.empty()) continue;
            std::wstring nLow = d.name;
            std::transform(nLow.begin(), nLow.end(), nLow.begin(), ::towlower);
            if (nLow == hintLow || nLow.find(hintLow) != std::wstring::npos) {
                id = d.id;
                name = d.name;
                return;
            }
        }
    };
    bindHint(settings_.inputDeviceId, settings_.inputDeviceName, inputDevices_);
    bindHint(settings_.outputDeviceId, settings_.outputDeviceName, outputDevices_);
}

void AppWindow::showDeviceMenu(const bool isInput, const D2D1_RECT_F& anchor)
{
    refreshDevices();
    const auto& list = isInput ? inputDevices_ : outputDevices_;
    const std::wstring& activeId = isInput ? settings_.inputDeviceId : settings_.outputDeviceId;

    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;

    for (UINT i = 0; i < list.size(); ++i) {
        const bool selected = (list[i].id == activeId);
        AppendMenuW(menu, MF_STRING | (selected ? MF_CHECKED : 0), i + 1, list[i].name.c_str());
    }

    POINT pt {static_cast<LONG>(std::round(dipToPx(anchor.left))),
              static_cast<LONG>(std::round(dipToPx(anchor.bottom)))};
    ClientToScreen(hwnd_, &pt);

    const UINT chosen = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
                                         pt.x, pt.y, hwnd_, nullptr);
    DestroyMenu(menu);

    if (chosen > 0 && chosen <= list.size()) {
        const auto& dev = list[chosen - 1];
        if (isInput) {
            settings_.inputDeviceId = dev.id;
            settings_.inputDeviceName = dev.id.empty() ? L"" : dev.name;
        } else {
            settings_.outputDeviceId = dev.id;
            settings_.outputDeviceName = dev.id.empty() ? L"" : dev.name;
        }
        audio_.setDevices(settings_.inputDeviceId, settings_.inputDeviceName,
                          settings_.outputDeviceId, settings_.outputDeviceName);
        markSettingsDirty();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void AppWindow::showF0Menu(const D2D1_RECT_F& anchor)
{
    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;
    const wchar_t* names[3] = {L"RMVPE (Recommended)", L"FCPE (Fast)", L"PM (Ultra-Light)"};
    for (int i = 0; i < 3; ++i) {
        AppendMenuW(menu, MF_STRING | (settings_.f0Method == i ? MF_CHECKED : 0),
                    static_cast<UINT>(i + 1), names[i]);
    }
    POINT pt {static_cast<LONG>(std::round(dipToPx(anchor.left))),
              static_cast<LONG>(std::round(dipToPx(anchor.top)))};
    ClientToScreen(hwnd_, &pt);

    const UINT chosen = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_BOTTOMALIGN,
                                         pt.x, pt.y, hwnd_, nullptr);
    DestroyMenu(menu);

    if (chosen >= 1 && chosen <= 3) {
        settings_.f0Method = static_cast<int>(chosen - 1);
        worker_.setParameter(rvc::kParamF0Method, static_cast<float>(settings_.f0Method));
        markSettingsDirty();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void AppWindow::pickRvcRoot()
{
    std::wstring selected;
    if (!pickFileOrFolderDialog(hwnd_, true, L"Select RVC Package Root Folder",
                                nullptr, nullptr, utf8ToWide(settings_.rvcRoot), selected))
        return;
    settings_.rvcRoot = wideToUtf8(selected);
    const std::string autoPy = settings_.rvcRoot + "\\runtime\\python.exe";
    if (pathIsFile(autoPy))
        settings_.pythonPath = autoPy;
    worker_.setPath(rvc::kStateRvcRoot, settings_.rvcRoot.c_str());
    worker_.setPath(rvc::kStatePythonPath, settings_.pythonPath.c_str());
    revalidateIfEngineActive();
    markSettingsDirty();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::pickPython()
{
    std::wstring initDir = parentDirectoryWide(settings_.pythonPath);
    if (initDir.empty() && !settings_.rvcRoot.empty())
        initDir = utf8ToWide(settings_.rvcRoot + "\\runtime");
    std::wstring selected;
    if (!pickFileOrFolderDialog(hwnd_, false, L"Select 64-bit Python Executable",
                                L"Executable (*.exe)", L"*.exe", initDir, selected))
        return;
    settings_.pythonPath = wideToUtf8(selected);
    worker_.setPath(rvc::kStatePythonPath, settings_.pythonPath.c_str());
    revalidateIfEngineActive();
    markSettingsDirty();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::pickModel()
{
    std::wstring initDir = parentDirectoryWide(settings_.modelPath);
    if (initDir.empty()) initDir = utf8ToWide(settings_.rvcRoot);
    std::wstring selected;
    if (!pickFileOrFolderDialog(hwnd_, false, L"Select RVC Model (.pth)",
                                L"RVC Model (*.pth)", L"*.pth", initDir, selected))
        return;
    settings_.modelPath = wideToUtf8(selected);
    worker_.setPath(rvc::kStateModelPath, settings_.modelPath.c_str());
    revalidateIfEngineActive();
    markSettingsDirty();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::pickIndex()
{
    std::wstring initDir = parentDirectoryWide(settings_.indexPath);
    if (initDir.empty()) initDir = parentDirectoryWide(settings_.modelPath);
    if (initDir.empty()) initDir = utf8ToWide(settings_.rvcRoot);
    std::wstring selected;
    if (!pickFileOrFolderDialog(hwnd_, false, L"Select RVC Index (.index)",
                                L"RVC Index (*.index)", L"*.index", initDir, selected))
        return;
    settings_.indexPath = wideToUtf8(selected);
    worker_.setPath(rvc::kStateIndexPath, settings_.indexPath.c_str());
    revalidateIfEngineActive();
    markSettingsDirty();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::clearIndex()
{
    if (settings_.indexPath.empty())
        return;
    settings_.indexPath.clear();
    worker_.setPath(rvc::kStateIndexPath, "");
    revalidateIfEngineActive();
    markSettingsDirty();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::revalidateIfEngineActive()
{
    if (!engineRequested_) {
        validationMessage_.clear();
        return;
    }
    const std::string err = validateRvcPaths(settings_);
    if (!err.empty()) {
        validationMessage_ = err;
        engineRequested_ = false;
        audio_.setEngineRequested(false);
        worker_.setEnabled(false);
    } else {
        validationMessage_.clear();
    }
}

void AppWindow::syncAllToBackends()
{
    worker_.setPath(rvc::kStateRvcRoot, settings_.rvcRoot.c_str());
    worker_.setPath(rvc::kStatePythonPath, settings_.pythonPath.c_str());
    worker_.setPath(rvc::kStateModelPath, settings_.modelPath.c_str());
    worker_.setPath(rvc::kStateIndexPath, settings_.indexPath.c_str());

    worker_.setParameter(rvc::kParamPitch, static_cast<float>(settings_.pitch));
    worker_.setParameter(rvc::kParamFormant, static_cast<float>(settings_.formant));
    worker_.setParameter(rvc::kParamIndexRate, static_cast<float>(settings_.indexRate));
    worker_.setParameter(rvc::kParamRmsMix, static_cast<float>(settings_.rmsMix));
    worker_.setParameter(rvc::kParamThreshold, static_cast<float>(settings_.threshold));
    worker_.setParameter(rvc::kParamBlockMs, static_cast<float>(settings_.blockMs));
    worker_.setParameter(rvc::kParamCrossfadeMs, static_cast<float>(settings_.crossfadeMs));
    worker_.setParameter(rvc::kParamExtraMs, static_cast<float>(settings_.contextMs));
    worker_.setParameter(rvc::kParamF0Method, static_cast<float>(settings_.f0Method));
    worker_.setParameter(rvc::kParamDryWet, static_cast<float>(settings_.mix / 100.0));
    worker_.setParameter(rvc::kParamOutputGain, static_cast<float>(settings_.outputGain));
    worker_.setParameter(rvc::kParamGpuPriority, settings_.gpuPriority ? 1.0f : 0.0f);
    worker_.setParameter(rvc::kParamMaxLatencyMs, static_cast<float>(settings_.maxLatencyMs));

    audio_.setDevices(settings_.inputDeviceId, settings_.inputDeviceName,
                      settings_.outputDeviceId, settings_.outputDeviceName);
    audio_.setOffPassthrough(settings_.offPassthrough);
    audio_.setDryWetPercent(static_cast<float>(settings_.mix));
    audio_.setOutputGainDb(static_cast<float>(settings_.outputGain));
}

void AppWindow::commitDeferredWorkerParams()
{
    deferredWorkerDirty_ = false;
    worker_.setParameter(rvc::kParamBlockMs, static_cast<float>(settings_.blockMs));
    worker_.setParameter(rvc::kParamCrossfadeMs, static_cast<float>(settings_.crossfadeMs));
    worker_.setParameter(rvc::kParamExtraMs, static_cast<float>(settings_.contextMs));
}

void AppWindow::setEngineEnabled(const bool enabled)
{
    if (enabled) {
        const std::string err = validateRvcPaths(settings_);
        if (!err.empty()) {
            validationMessage_ = err;
            engineRequested_ = false;
            audio_.setEngineRequested(false);
            worker_.setEnabled(false);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        validationMessage_.clear();
        if (deferredWorkerDirty_)
            commitDeferredWorkerParams();
        engineRequested_ = true;
        audio_.setEngineRequested(true);
        worker_.setEnabled(true);
        markSettingsDirty();
    } else {
        validationMessage_.clear();
        engineRequested_ = false;
        audio_.setEngineRequested(false);
        worker_.setEnabled(false);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::markSettingsDirty()
{
    settingsDirty_ = true;
    settingsSaveDue_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
}

void AppWindow::flushSettings(const bool force)
{
    if (!settingsDirty_)
        return;
    if (!force && std::chrono::steady_clock::now() < settingsSaveDue_)
        return;
    if (saveSettings(settings_)) {
        settingsDirty_ = false;
        settingsSaveFailed_ = false;
    } else {
        settingsSaveFailed_ = true;
        settingsSaveDue_ = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    }
}

void AppWindow::captureWindowPosition()
{
    if (!hwnd_)
        return;
    WINDOWPLACEMENT wp {sizeof(WINDOWPLACEMENT)};
    if (GetWindowPlacement(hwnd_, &wp)) {
        if (settings_.windowX != wp.rcNormalPosition.left
            || settings_.windowY != wp.rcNormalPosition.top) {
            settings_.windowX = wp.rcNormalPosition.left;
            settings_.windowY = wp.rcNormalPosition.top;
            settingsDirty_ = true;
        }
    }
}

std::wstring AppWindow::displayInputName() const
{
    for (const auto& d : inputDevices_) {
        if (d.id == settings_.inputDeviceId)
            return d.name;
    }
    if (!settings_.inputDeviceName.empty())
        return settings_.inputDeviceName + L" (Offline)";
    return L"System Default Microphone";
}

std::wstring AppWindow::displayOutputName() const
{
    for (const auto& d : outputDevices_) {
        if (d.id == settings_.outputDeviceId)
            return d.name;
    }
    if (!settings_.outputDeviceName.empty())
        return settings_.outputDeviceName + L" (Offline)";
    return L"System Default Output";
}

std::wstring AppWindow::filePartWide(const std::string& utf8Path)
{
    const std::wstring w = utf8ToWide(utf8Path);
    const auto sep = w.find_last_of(L"\\/");
    return sep == std::wstring::npos ? w : w.substr(sep + 1);
}

} // namespace gs
