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

// PS5-Inspired Minimalist Sony Palette — Cyan-Teal Accent, Calm Atmospheric Charcoal, Crisp Edges
// No orange/amber, no sci-fi HUD boxes, subtle planar lighting and crisp 2px architectural geometry.
constexpr D2D1_COLOR_F kColCanvas      = {13.f / 255.f, 18.f / 255.f, 21.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColLeftPlane   = {17.f / 255.f, 23.f / 255.f, 27.f / 255.f, 0.92f};
constexpr D2D1_COLOR_F kColSurface     = {23.f / 255.f, 31.f / 255.f, 36.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColHoverFill   = {1.f, 1.f, 1.f, 0.052f};
constexpr D2D1_COLOR_F kColActiveFill  = {1.f, 1.f, 1.f, 0.085f};
constexpr D2D1_COLOR_F kColRecessed    = {11.f / 255.f, 15.f / 255.f, 18.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColTrack       = {36.f / 255.f, 47.f / 255.f, 53.f / 255.f, 1.f};

constexpr D2D1_COLOR_F kColHairline    = {1.f, 1.f, 1.f, 0.075f};
constexpr D2D1_COLOR_F kColBorder      = {1.f, 1.f, 1.f, 0.14f};
constexpr D2D1_COLOR_F kColFocusRing   = {1.f, 1.f, 1.f, 0.58f};

constexpr D2D1_COLOR_F kColInk         = {245.f / 255.f, 248.f / 255.f, 250.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColInkDark     = {7.f / 255.f, 26.f / 255.f, 23.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColSecondary   = {174.f / 255.f, 188.f / 255.f, 195.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColMuted       = {118.f / 255.f, 134.f / 255.f, 142.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColDim         = {84.f / 255.f, 99.f / 255.f, 106.f / 255.f, 1.f};

constexpr D2D1_COLOR_F kColTeal        = {31.f / 255.f, 194.f / 255.f, 172.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColTealHi      = {78.f / 255.f, 227.f / 255.f, 206.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColTealSoft    = {31.f / 255.f, 194.f / 255.f, 172.f / 255.f, 0.14f};
constexpr D2D1_COLOR_F kColIce         = {56.f / 255.f, 198.f / 255.f, 232.f / 255.f, 1.f};
constexpr D2D1_COLOR_F kColIceSoft     = {56.f / 255.f, 198.f / 255.f, 232.f / 255.f, 0.15f};
constexpr D2D1_COLOR_F kColCrimson     = {217.f / 255.f, 65.f / 255.f, 76.f / 255.f, 1.f};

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

D2D1_ROUNDED_RECT sharpRect(const D2D1_RECT_F& r, const float radius = 2.0f) noexcept
{
    return D2D1::RoundedRect(r, radius, radius);
}

const wchar_t* statusLabel(const int status)
{
    switch (status) {
    case rvc::kStatusStarting: return L"Starting";
    case rvc::kStatusLoading:  return L"Loading Model";
    case rvc::kStatusReady:    return L"Active";
    case rvc::kStatusError:    return L"Error";
    default:                   return L"Standby";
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
    inlineEditBrush_ = CreateSolidBrush(RGB(23, 31, 36));
    buildLayout();
}

AppWindow::~AppWindow()
{
    closeInlineEdit(false);
    if (inlineEditFont_) {
        DeleteObject(inlineEditFont_);
        inlineEditFont_ = nullptr;
    }
    if (inlineEditBrush_) {
        DeleteObject(inlineEditBrush_);
        inlineEditBrush_ = nullptr;
    }
    tray_.destroy();
    discardRenderTarget();
    safeRelease(fontTitle_);
    safeRelease(fontTitleSub_);
    safeRelease(fontHeading_);
    safeRelease(fontLabel_);
    safeRelease(fontValue_);
    safeRelease(fontBody_);
    safeRelease(fontCaption_);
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

    auto makeFmt = [&](IDWriteTextFormat*& out, const wchar_t* family, const float size,
                       const DWRITE_FONT_WEIGHT weight, const DWRITE_TEXT_ALIGNMENT align,
                       const bool ellipsis = true) -> bool {
        if (FAILED(dwriteFactory_->CreateTextFormat(family, nullptr, weight,
                                                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                    size, L"en-us", &out))) {
            if (FAILED(dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, weight,
                                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                        size, L"en-us", &out)))
                return false;
        }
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

    // Native 1.5x PS5-style typography: serene Light headings, crisp Regular labels, high-contrast values
    bool ok = true;
    ok &= makeFmt(fontTitle_,    L"Segoe UI Variable Display", 25.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    ok &= makeFmt(fontTitleSub_, L"Segoe UI Variable Display", 25.f, DWRITE_FONT_WEIGHT_LIGHT,     DWRITE_TEXT_ALIGNMENT_LEADING, false);
    ok &= makeFmt(fontHeading_,  L"Segoe UI Variable Display", 20.f, DWRITE_FONT_WEIGHT_LIGHT,     DWRITE_TEXT_ALIGNMENT_LEADING, false);
    ok &= makeFmt(fontLabel_,    L"Segoe UI Variable Text",    15.5f, DWRITE_FONT_WEIGHT_NORMAL,   DWRITE_TEXT_ALIGNMENT_LEADING);
    ok &= makeFmt(fontValue_,    L"Segoe UI Variable Display", 17.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING, false);
    ok &= makeFmt(fontBody_,     L"Segoe UI Variable Text",    14.5f, DWRITE_FONT_WEIGHT_NORMAL,   DWRITE_TEXT_ALIGNMENT_LEADING);
    ok &= makeFmt(fontCaption_,  L"Segoe UI Variable Text",    12.5f, DWRITE_FONT_WEIGHT_NORMAL,   DWRITE_TEXT_ALIGNMENT_LEADING);
    ok &= makeFmt(fontButton_,   L"Segoe UI Variable Text",    16.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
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
    renderTarget_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);

    if (FAILED(renderTarget_->CreateSolidColorBrush(kColInk, &brush_))) {
        discardRenderTarget();
        return false;
    }

    // Quiet PS5 atmospheric gradient backdrop + soft top-right cyan-slate ambient depth
    {
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, {15.f / 255.f, 21.f / 255.f, 25.f / 255.f, 1.f}},
            {1.0f, {10.f / 255.f, 14.f / 255.f, 17.f / 255.f, 1.f}}
        };
        ID2D1GradientStopCollection* col = nullptr;
        if (SUCCEEDED(renderTarget_->CreateGradientStopCollection(stops, 2, &col)) && col) {
            renderTarget_->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties({0.f, 0.f}, {kLogicalWidth, kLogicalHeight}), col, &bgGrad_);
            col->Release();
        }
    }
    {
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, {31.f / 255.f, 194.f / 255.f, 172.f / 255.f, 0.085f}},
            {1.0f, {31.f / 255.f, 194.f / 255.f, 172.f / 255.f, 0.0f}}
        };
        ID2D1GradientStopCollection* col = nullptr;
        if (SUCCEEDED(renderTarget_->CreateGradientStopCollection(stops, 2, &col)) && col) {
            renderTarget_->CreateRadialGradientBrush(
                D2D1::RadialGradientBrushProperties({kLogicalWidth - 140.f, 80.f}, {0.f, 0.f}, 680.f, 440.f),
                col, &ambientGlow_);
            col->Release();
        }
    }
    return true;
}

void AppWindow::discardRenderTarget()
{
    safeRelease(ambientGlow_);
    safeRelease(bgGrad_);
    safeRelease(brush_);
    safeRelease(renderTarget_);
}

void AppWindow::buildLayout()
{
    sliders_.clear();
    buttons_.clear();

    // =========================================================================
    // LEFT PANEL (x = 0 .. 440, inner x = 36 .. 404, w = 368)
    // =========================================================================
    const float lx = 36.f;
    const float rx = kLeftColWidth - 36.f; // 404

    // 1. Master Engine Control
    buttons_.push_back({ControlId::ToggleEngine, {lx, 104.f, rx, 162.f}});
    statusLineRect_ = {lx, 170.f, rx, 194.f};

    // 2. Audio Routing
    buttons_.push_back({ControlId::RefreshDevices, {rx - 78.f, 214.f, rx, 242.f}});
    buttons_.push_back({ControlId::InputDevice,  {lx, 268.f, rx, 304.f}});
    inputMeterRect_  = {lx, 310.f, rx, 313.f};
    buttons_.push_back({ControlId::OutputDevice, {lx, 342.f, rx, 378.f}});
    outputMeterRect_ = {lx, 384.f, rx, 387.f};

    // 3. Model & Paths (full-row clickable list; Index has dedicated Clear button)
    const ControlId browseIds[4] = {
        ControlId::BrowseModel, ControlId::BrowseIndex,
        ControlId::BrowseRvcRoot, ControlId::BrowsePython
    };
    const float pathTop = 466.f;
    const float pathH = 48.f;
    const float pathGap = 4.f;
    for (int i = 0; i < 4; ++i) {
        const float y = pathTop + i * (pathH + pathGap);
        pathRowRects_[i] = {lx, y, rx, y + pathH};
        if (i == 1) {
            // Put ClearIndex before BrowseIndex so hitTestControl hits ClearIndex first
            buttons_.push_back({ControlId::ClearIndex, {rx - 36.f, y + 8.f, rx - 4.f, y + pathH - 8.f}});
            buttons_.push_back({browseIds[i],          {lx, y, rx - 40.f, y + pathH}});
        } else {
            buttons_.push_back({browseIds[i],          {lx, y, rx, y + pathH}});
        }
    }

    // 4. Preferences (4 clean PS5 full-width flat toggle rows)
    const float prefTop = 720.f;
    const float prefH = 38.f;
    buttons_.push_back({ControlId::OffPassthrough,  {lx, prefTop + 0.f * prefH, rx, prefTop + 1.f * prefH}});
    buttons_.push_back({ControlId::AutoStartEngine, {lx, prefTop + 1.f * prefH, rx, prefTop + 2.f * prefH}});
    buttons_.push_back({ControlId::MinimizeToTray,  {lx, prefTop + 2.f * prefH, rx, prefTop + 3.f * prefH}});
    buttons_.push_back({ControlId::StartAtLogin,    {lx, prefTop + 3.f * prefH, rx, prefTop + 4.f * prefH}});

    // =========================================================================
    // RIGHT WORKSPACE (x = 492 .. 1336, w = 844; 2 crisp PS5 columns of 400w)
    // =========================================================================
    const float wx0 = kLeftColWidth + 52.f;   // 492
    const float wx1 = kLogicalWidth - 44.f;   // 1336
    const float colGap = 44.f;
    const float colW = (wx1 - wx0 - colGap) * 0.5f; // 400
    const float colX[2] = {wx0, wx0 + colW + colGap};

    auto addSlider = [&](ControlId id, const wchar_t* label, const wchar_t* unit,
                         double minV, double maxV, double step, double defV,
                         int decimals, bool deferred, bool bipolar, const D2D1_RECT_F& rect) {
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
        spec.bipolar = bipolar;
        spec.cardRect = rect;
        spec.trackRect = {rect.left + 14.f, rect.bottom - 24.f, rect.right - 14.f, rect.bottom - 8.f};
        sliders_.push_back(spec);
    };

    // Section 1: Voice (4 rows x 2 cols, y = 148 .. 474)
    const float vTop = 148.f;
    const float rowH = 74.f;
    const float rowGap = 10.f;

    addSlider(ControlId::SliderPitch,      L"Pitch",       L" st", -24.0,  24.0,  1.0,   12.0, 0, false, true,
              {colX[0], vTop + 0 * (rowH + rowGap), colX[0] + colW, vTop + 0 * (rowH + rowGap) + rowH});
    addSlider(ControlId::SliderFormant,    L"Formant",     L" st", -12.0,  12.0,  0.01,   0.0, 2, false, true,
              {colX[1], vTop + 0 * (rowH + rowGap), colX[1] + colW, vTop + 0 * (rowH + rowGap) + rowH});

    addSlider(ControlId::SliderIndex,      L"Index Rate",  L"",      0.0,   1.0,  0.001,  0.0, 3, false, false,
              {colX[0], vTop + 1 * (rowH + rowGap), colX[0] + colW, vTop + 1 * (rowH + rowGap) + rowH});
    addSlider(ControlId::SliderRmsMix,     L"RMS Mix",     L"",      0.0,   1.0,  0.001,  0.0, 3, false, false,
              {colX[1], vTop + 1 * (rowH + rowGap), colX[1] + colW, vTop + 1 * (rowH + rowGap) + rowH});

    addSlider(ControlId::SliderGate,       L"Noise Gate",  L" dB", -60.0,   0.0,  0.1,  -60.0, 1, false, false,
              {colX[0], vTop + 2 * (rowH + rowGap), colX[0] + colW, vTop + 2 * (rowH + rowGap) + rowH});
    addSlider(ControlId::SliderMix,        L"Dry / Wet",   L" %",    0.0, 100.0,  0.1,  100.0, 1, false, false,
              {colX[1], vTop + 2 * (rowH + rowGap), colX[1] + colW, vTop + 2 * (rowH + rowGap) + rowH});

    addSlider(ControlId::SliderOutputGain, L"Output Gain", L" dB", -18.0,  12.0,  0.1,   12.0, 1, false, true,
              {colX[0], vTop + 3 * (rowH + rowGap), colX[0] + colW, vTop + 3 * (rowH + rowGap) + rowH});

    // F0 Method clean PS5 flat selector in Row 3 Right
    const float f0Top = vTop + 3 * (rowH + rowGap);
    f0GroupRect_ = {colX[1], f0Top, colX[1] + colW, f0Top + rowH};
    const float segY = f0Top + 34.f;
    const float segH = 32.f;
    const float segW = (colW - 28.f) / 3.f;
    buttons_.push_back({ControlId::F0Rmvpe, {colX[1] + 14.f,            segY, colX[1] + 14.f + segW,     segY + segH}});
    buttons_.push_back({ControlId::F0Fcpe,  {colX[1] + 14.f + segW,     segY, colX[1] + 14.f + segW * 2, segY + segH}});
    buttons_.push_back({ControlId::F0Pm,    {colX[1] + 14.f + segW * 2, segY, colX[1] + colW - 14.f,     segY + segH}});

    // Section 2: Engine & Latency (y = 568 .. 806)
    const float eTop = 568.f;
    addSlider(ControlId::SliderBlock,      L"Block Size",     L" ms",  20.0, 1000.0,  1.0,  200.0, 0, true, false,
              {colX[0], eTop + 0 * (rowH + rowGap), colX[0] + colW, eTop + 0 * (rowH + rowGap) + rowH});
    addSlider(ControlId::SliderCrossfade,  L"Crossfade",      L" ms",  10.0,  100.0,  1.0,   90.0, 0, true, false,
              {colX[1], eTop + 0 * (rowH + rowGap), colX[1] + colW, eTop + 0 * (rowH + rowGap) + rowH});

    addSlider(ControlId::SliderContext,    L"Context Window", L" ms", 500.0, 3000.0, 10.0, 2500.0, 0, true, false,
              {colX[0], eTop + 1 * (rowH + rowGap), colX[0] + colW, eTop + 1 * (rowH + rowGap) + rowH});
    addSlider(ControlId::SliderMaxLatency, L"Latency Budget", L" ms",
              rvc::kMinMaxLatencyMs, rvc::kMaxMaxLatencyMs, 10.0, rvc::kDefaultMaxLatencyMs, 0, false, false,
              {colX[1], eTop + 1 * (rowH + rowGap), colX[1] + colW, eTop + 1 * (rowH + rowGap) + rowH});

    // GPU Priority clean PS5 full-width toggle row
    gpuRowRect_ = {wx0, eTop + 2 * (rowH + rowGap) + 8.f, wx1, eTop + 2 * (rowH + rowGap) + 70.f};
    buttons_.push_back({ControlId::ToggleGpuPriority, gpuRowRect_});
}

void AppWindow::computeCenteredWindowRect(const UINT dpi, const DWORD style, RECT& outRect) const
{
    POINT cursorPt {};
    GetCursorPos(&cursorPt);
    HMONITOR mon = MonitorFromPoint(cursorPt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi {sizeof(MONITORINFO)};
    RECT work {0, 0, 1920, 1040};
    if (mon && GetMonitorInfoW(mon, &mi))
        work = mi.rcWork;

    const float scale = static_cast<float>(dpi) / 96.0f;
    const float desiredClientW = kLogicalWidth * scale;
    const float desiredClientH = kLogicalHeight * scale;

    RECT frameProbe {0, 0, 100, 100};
    AdjustWindowRectExForDpi(&frameProbe, style, FALSE, 0, dpi);
    const int chromeW = (frameProbe.right - frameProbe.left) - 100;
    const int chromeH = (frameProbe.bottom - frameProbe.top) - 100;

    const int workW = std::max(400, static_cast<int>(work.right - work.left));
    const int workH = std::max(300, static_cast<int>(work.bottom - work.top));
    const float maxClientW = std::max(320.0f, static_cast<float>(workW - chromeW) * 0.94f);
    const float maxClientH = std::max(240.0f, static_cast<float>(workH - chromeH) * 0.94f);
    const float fit = std::min(1.0f, std::min(maxClientW / desiredClientW, maxClientH / desiredClientH));

    const int clientW = static_cast<int>(std::round(desiredClientW * fit));
    const int clientH = static_cast<int>(std::round(desiredClientH * fit));
    const int winW = clientW + chromeW;
    const int winH = clientH + chromeH;

    const int posX = work.left + (workW - winW) / 2;
    const int posY = work.top + (workH - winH) / 2;
    outRect = {posX, posY, posX + winW, posY + winH};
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

    HDC screenDc = GetDC(nullptr);
    dpi_ = screenDc ? static_cast<UINT>(GetDeviceCaps(screenDc, LOGPIXELSX)) : 96;
    if (screenDc) ReleaseDC(nullptr, screenDc);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT winRect {};
    computeCenteredWindowRect(dpi_, style, winRect);

    hwnd_ = CreateWindowExW(0, kWindowClassName, L"GS RVC Realtime", style,
                            winRect.left, winRect.top,
                            winRect.right - winRect.left, winRect.bottom - winRect.top,
                            nullptr, nullptr, instance_, this);
    if (!hwnd_)
        return false;

    // Seamless PS5 matte slate Windows 11 titlebar + crisp hairline border
    const BOOL darkMode = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &darkMode, sizeof(darkMode));
    const COLORREF captionColor = RGB(15, 21, 25);
    DwmSetWindowAttribute(hwnd_, 35 /* DWMWA_CAPTION_COLOR */, &captionColor, sizeof(captionColor));
    const COLORREF borderColor = RGB(42, 54, 60);
    DwmSetWindowAttribute(hwnd_, 34 /* DWMWA_BORDER_COLOR */, &borderColor, sizeof(borderColor));

    // Re-center accurately if the target monitor's DPI differs from system DPI
    const UINT actualDpi = GetDpiForWindow(hwnd_);
    if (actualDpi != dpi_ && actualDpi > 0) {
        dpi_ = actualDpi;
        computeCenteredWindowRect(dpi_, style, winRect);
        SetWindowPos(hwnd_, nullptr, winRect.left, winRect.top,
                     winRect.right - winRect.left, winRect.bottom - winRect.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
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
    flushSettings(true);
    ShowWindow(hwnd_, SW_HIDE);
    updateTimerCadence();
}

void AppWindow::requestExit()
{
    exiting_ = true;
    closeInlineEdit(false);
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
    } else if (msg == WM_CHAR) {
        if (wParam == VK_RETURN || wParam == VK_ESCAPE)
            return 0;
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
    case WM_CTLCOLOREDIT:
        if (reinterpret_cast<HWND>(lParam) == inlineEdit_ && inlineEditBrush_) {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, RGB(245, 248, 250));
            SetBkColor(hdc, RGB(23, 31, 36));
            return reinterpret_cast<LRESULT>(inlineEditBrush_);
        }
        break;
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
    case WM_ENDSESSION:
        if (wParam != FALSE) {
            closeInlineEdit(false);
            flushSettings(true);
            audio_.stop();
            worker_.setEnabled(false);
        }
        return 0;
    case WM_DESTROY:
        if (timerId_) {
            KillTimer(hwnd_, timerId_);
            timerId_ = 0;
        }
        flushSettings(true);
        tray_.destroy();
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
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
    if (deferredWorkerDirty_ && draggingSlider_ == ControlId::None && now >= deferredWorkerDue_)
        commitDeferredWorkerParams();
    flushSettings(false);

    bool devicesRefreshed = false;
    if (audio_.consumeDeviceListChanged()) {
        refreshDevices();
        devicesRefreshed = true;
    }

    const float prevIn = smoothInMeter_;
    const float prevOut = smoothOutMeter_;
    const float prevHoldIn = peakHoldIn_;
    const float prevHoldOut = peakHoldOut_;
    lastAudioTelemetry_ = audio_.telemetry();

    auto updateMeter = [](float raw, float& smooth, float& hold, int& holdFrames) {
        const float target = linearPeakToMeter(raw);
        smooth = target > smooth ? target : smooth * 0.82f;
        if (smooth < 0.004f) smooth = 0.0f;
        if (target >= hold) {
            hold = target;
            holdFrames = 22;
        } else if (holdFrames > 0) {
            --holdFrames;
        } else {
            hold *= 0.90f;
            if (hold < 0.004f) hold = 0.0f;
        }
    };
    updateMeter(lastAudioTelemetry_.inputPeak, smoothInMeter_, peakHoldIn_, peakHoldInFrames_);
    updateMeter(lastAudioTelemetry_.outputPeak, smoothOutMeter_, peakHoldOut_, peakHoldOutFrames_);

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
        swprintf_s(extra, L"Active (%d ms infer / %d ms age)", inferInt, ageInt);
        tip += extra;
    } else {
        tip += statusLabel(wStatus);
    }
    tray_.update(tState, tip);

    if (IsWindowVisible(hwnd_)) {
        const std::string wText = worker_.statusText();
        const std::string gText = worker_.gpuPriorityText();
        const bool visualDirty =
            devicesRefreshed
            || std::abs(smoothInMeter_ - prevIn) > 0.002f
            || std::abs(smoothOutMeter_ - prevOut) > 0.002f
            || std::abs(peakHoldIn_ - prevHoldIn) > 0.002f
            || std::abs(peakHoldOut_ - prevHoldOut) > 0.002f
            || wStatus != lastRenderedWorkerStatus_
            || inferInt != lastRenderedInferMs_
            || ageInt != lastRenderedAgeMs_
            || dropInt != lastRenderedDrop_
            || wText != lastRenderedWorkerText_
            || gText != lastRenderedGpuText_
            || lastAudioTelemetry_.active != lastRenderedAudioActive_
            || lastAudioTelemetry_.loopbackWarning != lastRenderedLoopback_
            || lastAudioTelemetry_.statusText != lastRenderedAudioText_
            || settingsSaveFailed_ != lastRenderedSaveFailed_;
        if (visualDirty) {
            lastRenderedWorkerStatus_ = wStatus;
            lastRenderedInferMs_ = inferInt;
            lastRenderedAgeMs_ = ageInt;
            lastRenderedDrop_ = dropInt;
            lastRenderedWorkerText_ = wText;
            lastRenderedGpuText_ = gText;
            lastRenderedAudioActive_ = lastAudioTelemetry_.active;
            lastRenderedLoopback_ = lastAudioTelemetry_.loopbackWarning;
            lastRenderedAudioText_ = lastAudioTelemetry_.statusText;
            lastRenderedSaveFailed_ = settingsSaveFailed_;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

float AppWindow::measureTextWidth(const std::wstring& text, IDWriteTextFormat* fmt) const
{
    if (text.empty() || !dwriteFactory_ || !fmt)
        return 0.0f;
    IDWriteTextLayout* layout = nullptr;
    if (FAILED(dwriteFactory_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                                                fmt, 2000.f, 100.f, &layout)) || !layout)
        return 0.0f;
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_TEXT_METRICS m {};
    const float w = SUCCEEDED(layout->GetMetrics(&m)) ? m.widthIncludingTrailingWhitespace : 0.0f;
    layout->Release();
    return w;
}

void AppWindow::drawSharpToggle(const float rightX, const float midY, const bool on, const bool hovered)
{
    // Crisp architectural PS5 rectangular switch (2px track, 1px square knob)
    constexpr float trackW = 38.f;
    constexpr float trackH = 20.f;
    const D2D1_RECT_F track {rightX - trackW, midY - trackH * 0.5f, rightX, midY + trackH * 0.5f};

    brush_->SetColor(on ? kColTeal : kColRecessed);
    renderTarget_->FillRoundedRectangle(sharpRect(track, 2.f), brush_);

    brush_->SetColor(on ? kColTeal : (hovered ? kColFocusRing : kColBorder));
    renderTarget_->DrawRoundedRectangle(sharpRect(track, 2.f), brush_, 1.0f);

    constexpr float knob = 12.f;
    const float knobX = on ? (track.right - knob - 4.f) : (track.left + 4.f);
    const D2D1_RECT_F knobRect {knobX, midY - knob * 0.5f, knobX + knob, midY + knob * 0.5f};
    brush_->SetColor(on ? kColInk : (hovered ? kColSecondary : kColMuted));
    renderTarget_->FillRoundedRectangle(sharpRect(knobRect, 1.f), brush_);
}

void AppWindow::drawFlatMeter(const D2D1_RECT_F& rect, const float level, const float peakHold)
{
    // Calm Sony/PS5 razor-thin continuous flat level bar + subtle peak marker
    brush_->SetColor(kColTrack);
    renderTarget_->FillRectangle(rect, brush_);

    const float totalW = rect.right - rect.left;
    const float fillW = totalW * std::clamp(level, 0.0f, 1.0f);
    if (fillW > 0.5f) {
        const D2D1_COLOR_F col = (level > 0.88f) ? kColCrimson : kColTeal;
        brush_->SetColor(col);
        renderTarget_->FillRectangle({rect.left, rect.top, rect.left + fillW, rect.bottom}, brush_);
    }

    if (peakHold > 0.02f) {
        const float px = rect.left + totalW * std::clamp(peakHold, 0.0f, 1.0f);
        brush_->SetColor(peakHold > 0.88f ? kColCrimson : kColTealHi);
        renderTarget_->FillRectangle({px - 1.5f, rect.top, px + 0.5f, rect.bottom}, brush_);
    }
}

void AppWindow::drawPowerGlyph(const float cx, const float cy, const float radius, const D2D1_COLOR_F color)
{
    ID2D1PathGeometry* arc = nullptr;
    if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&arc)) && arc) {
        ID2D1GeometrySink* sink = nullptr;
        if (SUCCEEDED(arc->Open(&sink)) && sink) {
            constexpr float kAngle = 0.72f;
            const D2D1_POINT_2F start {cx + radius * std::sin(kAngle), cy - radius * std::cos(kAngle)};
            const D2D1_POINT_2F end   {cx - radius * std::sin(kAngle), cy - radius * std::cos(kAngle)};
            sink->BeginFigure(start, D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddArc(D2D1::ArcSegment(end, D2D1::SizeF(radius, radius), 0.0f,
                                          D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            sink->Release();
        }
        brush_->SetColor(color);
        renderTarget_->DrawGeometry(arc, brush_, 2.0f);
        arc->Release();
    }
    brush_->SetColor(color);
    renderTarget_->DrawLine({cx, cy - radius - 1.6f}, {cx, cy - 0.2f}, brush_, 2.0f);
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

    drawBackdrop();
    drawTopBar();
    drawLeftColumn();
    drawRightWorkspace();

    renderTarget_->SetTransform(D2D1::Matrix3x2F::Identity());
    const HRESULT hr = renderTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET)
        discardRenderTarget();
}

void AppWindow::drawBackdrop()
{
    const D2D1_RECT_F full {0.f, 0.f, kLogicalWidth, kLogicalHeight};
    if (bgGrad_)
        renderTarget_->FillRectangle(full, bgGrad_);
    else
        renderTarget_->Clear(kColCanvas);

    if (ambientGlow_)
        renderTarget_->FillRectangle(full, ambientGlow_);
}

void AppWindow::drawTopBar()
{
    // Subtle translucent header plane + whisper-thin hairline divider
    brush_->SetColor(kColHairline);
    renderTarget_->DrawLine({0.f, kTopBarHeight - 0.5f}, {kLogicalWidth, kTopBarHeight - 0.5f}, brush_, 1.0f);

    // Crisp architectural Cyan-Teal vertical bar + clean PS5 wordmark
    brush_->SetColor(kColTeal);
    renderTarget_->FillRectangle({36.f, 24.f, 39.5f, 52.f}, brush_);

    brush_->SetColor(kColInk);
    renderTarget_->DrawTextW(L"GS RVC", 6, fontTitle_, {52.f, 16.f, 175.f, 60.f}, brush_);
    const float mainW = measureTextWidth(L"GS RVC", fontTitle_);
    brush_->SetColor(kColMuted);
    renderTarget_->DrawTextW(L"Realtime", 8, fontTitleSub_,
                             {52.f + mainW + 10.f, 16.f, 360.f, 60.f}, brush_);

    // Right: Calm single-line PS5 status + telemetry readout (no noisy pill bubble)
    const int st = worker_.status();
    const bool hasErr = !validationMessage_.empty() || st == rvc::kStatusError;

    std::wstring statusStr;
    D2D1_COLOR_F indicatorCol = kColDim;
    D2D1_COLOR_F textCol = kColMuted;

    if (hasErr) {
        statusStr = validationMessage_.empty() ? L"Error" : L"Configuration Required";
        indicatorCol = kColCrimson;
        textCol = kColCrimson;
    } else if (st == rvc::kStatusReady) {
        wchar_t buf[128] {};
        swprintf_s(buf, L"Active   \u00B7   %.0f ms infer   \u00B7   %.0f ms age   \u00B7   %.0f drop",
                   worker_.inferMs(), worker_.audioAgeMs(), worker_.droppedBlocks());
        statusStr = buf;
        indicatorCol = kColTeal;
        textCol = kColSecondary;
    } else if (st == rvc::kStatusLoading || st == rvc::kStatusStarting) {
        statusStr = statusLabel(st);
        indicatorCol = kColIce;
        textCol = kColIce;
    } else {
        statusStr = settings_.offPassthrough ? L"Standby   \u00B7   Dry Passthrough" : L"Standby";
        indicatorCol = settings_.offPassthrough ? kColTeal : kColDim;
        textCol = kColMuted;
    }

    const float rightEdge = kLogicalWidth - 44.f;
    const float strW = measureTextWidth(statusStr, fontBody_);
    const float sqX = rightEdge - strW - 18.f;
    const float midY = kTopBarHeight * 0.5f;

    // Crisp 6x6 square status indicator (architectural, not circular)
    brush_->SetColor(indicatorCol);
    renderTarget_->FillRectangle({sqX, midY - 3.f, sqX + 6.f, midY + 3.f}, brush_);

    brush_->SetColor(textCol);
    renderTarget_->DrawTextW(statusStr.c_str(), static_cast<UINT32>(statusStr.size()), fontBody_,
                             {rightEdge - strW - 2.f, 18.f, rightEdge, 58.f}, brush_);
}

void AppWindow::drawLeftColumn()
{
    brush_->SetColor(kColLeftPlane);
    renderTarget_->FillRectangle({0.f, kTopBarHeight, kLeftColWidth, kLogicalHeight}, brush_);

    brush_->SetColor(kColHairline);
    renderTarget_->DrawLine({kLeftColWidth - 0.5f, kTopBarHeight},
                            {kLeftColWidth - 0.5f, kLogicalHeight}, brush_, 1.0f);

    const float lx = 36.f;
    const float rx = kLeftColWidth - 36.f;

    // -------------------------------------------------------------------------
    // 1. Master Engine Switch (Crisp 2px architectural PS5 action button)
    // -------------------------------------------------------------------------
    for (const auto& b : buttons_) {
        if (b.id != ControlId::ToggleEngine)
            continue;
        const bool hov = (hoveredControl_ == b.id);
        const bool on = engineRequested_;
        const int st = worker_.status();
        const bool loading = on && (st == rvc::kStatusLoading || st == rvc::kStatusStarting);

        D2D1_COLOR_F bg = hov ? kColActiveFill : kColHoverFill;
        D2D1_COLOR_F bdr = hov ? kColFocusRing : kColBorder;
        D2D1_COLOR_F fg = kColInk;

        if (on && !loading) {
            bg = hov ? kColTealHi : kColTeal;
            bdr = hov ? kColInk : kColTeal;
            fg = kColInkDark;
        } else if (loading) {
            bg = kColIceSoft;
            bdr = kColIce;
            fg = kColIce;
        }

        brush_->SetColor(bg);
        renderTarget_->FillRoundedRectangle(sharpRect(b.rect, 2.f), brush_);
        brush_->SetColor(bdr);
        renderTarget_->DrawRoundedRectangle(sharpRect(b.rect, 2.f), brush_, hov || on ? 1.5f : 1.0f);

        const wchar_t* label = on ? (loading ? L"Loading Model..." : L"Engine Active") : L"Start Engine";
        const float glyphR = 8.5f;
        const float labelW = measureTextWidth(label, fontButton_);
        const float totalW = glyphR * 2.f + 13.f + labelW;
        const float startX = (b.rect.left + b.rect.right - totalW) * 0.5f;
        const float midY = (b.rect.top + b.rect.bottom) * 0.5f;

        drawPowerGlyph(startX + glyphR, midY + 0.5f, glyphR, fg);
        brush_->SetColor(fg);
        fontButton_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        renderTarget_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fontButton_,
                                 {startX + glyphR * 2.f + 13.f, b.rect.top, b.rect.right - 8.f, b.rect.bottom}, brush_);
        fontButton_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        break;
    }

    // Quiet single status line beneath master button
    std::wstring detail;
    D2D1_COLOR_F detailCol = kColMuted;
    if (!validationMessage_.empty()) {
        detail = utf8ToWide(validationMessage_);
        detailCol = kColCrimson;
    } else if (settingsSaveFailed_) {
        detail = L"Settings save failed — check folder permissions";
        detailCol = kColCrimson;
    } else if (lastAudioTelemetry_.loopbackWarning) {
        detail = L"Loopback warning: Input matches Output";
        detailCol = kColCrimson;
    } else if (!lastAudioTelemetry_.active && (engineRequested_ || settings_.offPassthrough)) {
        detail = lastAudioTelemetry_.statusText;
        detailCol = kColIce;
    } else if (worker_.status() == rvc::kStatusOff) {
        detail = settings_.offPassthrough
            ? L"Dry microphone passthrough enabled"
            : L"Ready to start voice conversion";
        detailCol = kColMuted;
    } else {
        detail = utf8ToWide(worker_.statusText());
        if (worker_.status() == rvc::kStatusReady) detailCol = kColTeal;
        else if (worker_.status() == rvc::kStatusError) detailCol = kColCrimson;
        else detailCol = kColIce;
    }
    brush_->SetColor(detailCol);
    renderTarget_->DrawTextW(detail.c_str(), static_cast<UINT32>(detail.size()), fontCaption_,
                             statusLineRect_, brush_);

    // -------------------------------------------------------------------------
    // 2. Audio Section
    // -------------------------------------------------------------------------
    brush_->SetColor(kColInk);
    renderTarget_->DrawTextW(L"Audio", 5, fontHeading_, {lx, 212.f, 260.f, 242.f}, brush_);

    for (const auto& b : buttons_) {
        if (b.id == ControlId::RefreshDevices) {
            const bool hov = (hoveredControl_ == b.id);
            if (hov) {
                brush_->SetColor(kColHoverFill);
                renderTarget_->FillRoundedRectangle(sharpRect(b.rect, 2.f), brush_);
                brush_->SetColor(kColFocusRing);
                renderTarget_->DrawRoundedRectangle(sharpRect(b.rect, 2.f), brush_, 1.2f);
            }
            brush_->SetColor(hov ? kColInk : kColMuted);
            fontCaption_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            renderTarget_->DrawTextW(L"Refresh", 7, fontCaption_, b.rect, brush_);
            fontCaption_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            break;
        }
    }

    brush_->SetColor(kColMuted);
    renderTarget_->DrawTextW(L"Input", 5, fontCaption_, {lx, 246.f, rx, 266.f}, brush_);
    renderTarget_->DrawTextW(L"Output", 6, fontCaption_, {lx, 320.f, rx, 340.f}, brush_);

    auto drawSelector = [&](ControlId id, const std::wstring& text) {
        for (const auto& b : buttons_) {
            if (b.id != id) continue;
            const bool hov = (hoveredControl_ == id);
            brush_->SetColor(hov ? kColActiveFill : kColHoverFill);
            renderTarget_->FillRoundedRectangle(sharpRect(b.rect, 2.f), brush_);
            brush_->SetColor(hov ? kColFocusRing : kColBorder);
            renderTarget_->DrawRoundedRectangle(sharpRect(b.rect, 2.f), brush_, hov ? 1.5f : 1.0f);

            brush_->SetColor(kColInk);
            renderTarget_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), fontBody_,
                                     {b.rect.left + 12.f, b.rect.top, b.rect.right - 30.f, b.rect.bottom}, brush_);

            const float cx = b.rect.right - 15.f;
            const float cy = (b.rect.top + b.rect.bottom) * 0.5f;
            brush_->SetColor(hov ? kColInk : kColMuted);
            renderTarget_->DrawLine({cx - 4.5f, cy - 2.2f}, {cx, cy + 2.4f}, brush_, 1.5f);
            renderTarget_->DrawLine({cx, cy + 2.4f}, {cx + 4.5f, cy - 2.2f}, brush_, 1.5f);
            break;
        }
    };
    drawSelector(ControlId::InputDevice, displayInputName());
    drawSelector(ControlId::OutputDevice, displayOutputName());
    drawFlatMeter(inputMeterRect_, smoothInMeter_, peakHoldIn_);
    drawFlatMeter(outputMeterRect_, smoothOutMeter_, peakHoldOut_);

    std::wstring audioNote;
    D2D1_COLOR_F noteCol = kColDim;
    if (lastAudioTelemetry_.loopbackWarning) {
        audioNote = L"Loopback warning";
        noteCol = kColCrimson;
    } else if (lastAudioTelemetry_.active) {
        const std::wstring sr = (lastAudioTelemetry_.sampleRate % 1000 == 0)
            ? std::to_wstring(lastAudioTelemetry_.sampleRate / 1000)
            : (std::to_wstring(lastAudioTelemetry_.sampleRate / 1000) + L"."
               + std::to_wstring((lastAudioTelemetry_.sampleRate % 1000) / 100));
        audioNote = L"WASAPI " + sr + L" kHz  \u00B7  " + std::to_wstring(lastAudioTelemetry_.captureBufferFrames) + L" frames";
        noteCol = kColTeal;
    } else {
        audioNote = L"Audio idle";
    }
    brush_->SetColor(noteCol);
    renderTarget_->DrawTextW(audioNote.c_str(), static_cast<UINT32>(audioNote.size()), fontCaption_,
                             {lx, 392.f, rx, 412.f}, brush_);

    // -------------------------------------------------------------------------
    // 3. Model & Paths (Borderless flat PS5 list rows)
    // -------------------------------------------------------------------------
    brush_->SetColor(kColInk);
    renderTarget_->DrawTextW(L"Model & Paths", 13, fontHeading_, {lx, 428.f, rx, 458.f}, brush_);

    const wchar_t* labels[4] = {L"Voice Model", L"Index File", L"RVC Root", L"Python Runtime"};
    const ControlId browseIds[4] = {
        ControlId::BrowseModel, ControlId::BrowseIndex,
        ControlId::BrowseRvcRoot, ControlId::BrowsePython
    };
    const std::wstring values[4] = {
        filePartWide(settings_.modelPath),
        filePartWide(settings_.indexPath),
        utf8ToWide(settings_.rvcRoot),
        utf8ToWide(settings_.pythonPath)
    };

    for (int i = 0; i < 4; ++i) {
        const auto& r = pathRowRects_[i];
        const bool hov = (hoveredControl_ == browseIds[i]);
        if (hov) {
            brush_->SetColor(kColHoverFill);
            renderTarget_->FillRoundedRectangle(sharpRect(r, 2.f), brush_);
            brush_->SetColor(kColFocusRing);
            renderTarget_->DrawRoundedRectangle(sharpRect(r, 2.f), brush_, 1.5f);
        } else {
            brush_->SetColor(kColHairline);
            renderTarget_->DrawLine({r.left, r.bottom}, {r.right, r.bottom}, brush_, 1.0f);
        }

        if (i == 0) {
            brush_->SetColor(kColTeal);
            renderTarget_->FillRectangle({r.left, r.top + 9.f, r.left + 3.f, r.bottom - 9.f}, brush_);
        }

        const float textL = (i == 0) ? r.left + 12.f : r.left + 8.f;
        const float textR = (i == 1) ? r.right - 44.f : r.right - 26.f;

        brush_->SetColor(i == 0 ? kColTeal : kColMuted);
        renderTarget_->DrawTextW(labels[i], static_cast<UINT32>(wcslen(labels[i])), fontCaption_,
                                 {textL, r.top + 4.f, textR, r.top + 22.f}, brush_);

        const bool empty = values[i].empty();
        const std::wstring shown = empty ? (i == 1 ? L"None (optional)" : L"Select...") : values[i];
        brush_->SetColor(empty ? kColDim : (i == 0 ? kColInk : kColSecondary));
        renderTarget_->DrawTextW(shown.c_str(), static_cast<UINT32>(shown.size()), fontBody_,
                                 {textL, r.top + 22.f, textR, r.bottom - 4.f}, brush_);

        if (i != 1) {
            const float cx = r.right - 12.f;
            const float cy = (r.top + r.bottom) * 0.5f;
            brush_->SetColor(hov ? kColInk : kColDim);
            renderTarget_->DrawLine({cx - 3.f, cy - 4.5f}, {cx + 2.f, cy}, brush_, 1.5f);
            renderTarget_->DrawLine({cx + 2.f, cy}, {cx - 3.f, cy + 4.5f}, brush_, 1.5f);
        }
    }

    for (const auto& b : buttons_) {
        if (b.id == ControlId::ClearIndex) {
            const bool hov = (hoveredControl_ == b.id);
            if (hov) {
                brush_->SetColor(kColHoverFill);
                renderTarget_->FillRoundedRectangle(sharpRect(b.rect, 2.f), brush_);
                brush_->SetColor(kColCrimson);
                renderTarget_->DrawRoundedRectangle(sharpRect(b.rect, 2.f), brush_, 1.2f);
            }
            brush_->SetColor(hov ? kColInk : kColMuted);
            renderTarget_->DrawTextW(L"\u00D7", 1, fontButton_, b.rect, brush_);
            break;
        }
    }

    // -------------------------------------------------------------------------
    // 4. Preferences (4 clean PS5 flat toggle rows)
    // -------------------------------------------------------------------------
    brush_->SetColor(kColInk);
    renderTarget_->DrawTextW(L"Preferences", 11, fontHeading_, {lx, 686.f, rx, 716.f}, brush_);

    struct PrefDef {
        ControlId id;
        const wchar_t* label;
        bool on;
    };
    const PrefDef prefs[4] = {
        {ControlId::OffPassthrough,  L"Dry Passthrough When Off", settings_.offPassthrough},
        {ControlId::AutoStartEngine, L"Auto-Start on Launch",     settings_.autoStartEngine},
        {ControlId::MinimizeToTray,  L"Minimize to System Tray",  settings_.minimizeToTray},
        {ControlId::StartAtLogin,    L"Start at Windows Login",   settings_.startAtLogin},
    };

    for (const auto& p : prefs) {
        for (const auto& b : buttons_) {
            if (b.id != p.id) continue;
            const bool hov = (hoveredControl_ == p.id);
            if (hov) {
                brush_->SetColor(kColHoverFill);
                renderTarget_->FillRoundedRectangle(sharpRect(b.rect, 2.f), brush_);
                brush_->SetColor(kColFocusRing);
                renderTarget_->DrawRoundedRectangle(sharpRect(b.rect, 2.f), brush_, 1.4f);
            } else {
                brush_->SetColor(kColHairline);
                renderTarget_->DrawLine({b.rect.left, b.rect.bottom}, {b.rect.right, b.rect.bottom}, brush_, 1.0f);
            }

            brush_->SetColor(p.on || hov ? kColInk : kColSecondary);
            renderTarget_->DrawTextW(p.label, static_cast<UINT32>(wcslen(p.label)), fontBody_,
                                     {b.rect.left + 8.f, b.rect.top, b.rect.right - 52.f, b.rect.bottom}, brush_);
            drawSharpToggle(b.rect.right - 8.f, (b.rect.top + b.rect.bottom) * 0.5f, p.on, hov);
            break;
        }
    }
}

void AppWindow::drawSliderRow(const SliderSpec& s, const bool warnAccent)
{
    const bool active = (draggingSlider_ == s.id);
    const bool hovered = (hoveredControl_ == s.id);

    // Borderless PS5 minimalist item: whisper-thin bottom hairline idle, crisp focus frame on hover/drag
    if (active || hovered) {
        brush_->SetColor(active ? kColActiveFill : kColHoverFill);
        renderTarget_->FillRoundedRectangle(sharpRect(s.cardRect, 2.f), brush_);
        brush_->SetColor(warnAccent ? kColCrimson : (active ? kColTeal : kColFocusRing));
        renderTarget_->DrawRoundedRectangle(sharpRect(s.cardRect, 2.f), brush_, 1.5f);
    } else {
        brush_->SetColor(warnAccent ? kColCrimson : kColHairline);
        renderTarget_->DrawLine({s.cardRect.left, s.cardRect.bottom},
                                {s.cardRect.right, s.cardRect.bottom}, brush_, 1.0f);
    }

    // Label top-left
    brush_->SetColor(warnAccent ? kColCrimson : (active || hovered ? kColInk : kColSecondary));
    renderTarget_->DrawTextW(s.label, static_cast<UINT32>(wcslen(s.label)), fontLabel_,
                             {s.cardRect.left + 14.f, s.cardRect.top + 8.f,
                              s.cardRect.right - 110.f, s.cardRect.top + 36.f}, brush_);

    // Crisp numeric readout top-right
    const double val = getSliderValue(s.id);
    const std::wstring valText = formatSliderValue(s, val);
    if (inlineEditControl_ != s.id) {
        brush_->SetColor(warnAccent ? kColCrimson : (active ? kColTealHi : kColInk));
        renderTarget_->DrawTextW(valText.c_str(), static_cast<UINT32>(valText.size()), fontValue_,
                                 {s.cardRect.left + 120.f, s.cardRect.top + 8.f,
                                  s.cardRect.right - 14.f, s.cardRect.top + 36.f}, brush_);
    }

    // Razor-clean 3px straight fader bar + crisp architectural vertical thumb (no round rings)
    const float midY = (s.trackRect.top + s.trackRect.bottom) * 0.5f;
    const float norm = static_cast<float>(std::clamp((val - s.minVal) / (s.maxVal - s.minVal), 0.0, 1.0));
    const float trackW = s.trackRect.right - s.trackRect.left;
    const float thumbX = s.trackRect.left + norm * trackW;

    brush_->SetColor(kColTrack);
    renderTarget_->FillRectangle({s.trackRect.left, midY - 1.5f, s.trackRect.right, midY + 1.5f}, brush_);

    if (s.bipolar && s.minVal < 0.0 && s.maxVal > 0.0) {
        const float zeroNorm = static_cast<float>((0.0 - s.minVal) / (s.maxVal - s.minVal));
        const float zeroX = s.trackRect.left + zeroNorm * trackW;
        brush_->SetColor(kColBorder);
        renderTarget_->FillRectangle({zeroX - 0.5f, midY - 6.f, zeroX + 0.5f, midY + 6.f}, brush_);

        const float fillL = std::min(zeroX, thumbX);
        const float fillR = std::max(zeroX, thumbX);
        brush_->SetColor(warnAccent ? kColCrimson : kColTeal);
        renderTarget_->FillRectangle({fillL, midY - 1.5f, fillR, midY + 1.5f}, brush_);
    } else {
        brush_->SetColor(warnAccent ? kColCrimson : kColTeal);
        renderTarget_->FillRectangle({s.trackRect.left, midY - 1.5f, thumbX, midY + 1.5f}, brush_);
    }

    // Crisp vertical precision indicator (4 x 16, 1px corner)
    const float halfW = (active || hovered) ? 2.5f : 2.0f;
    const float halfH = (active || hovered) ? 8.5f : 7.0f;
    const D2D1_RECT_F thumb {thumbX - halfW, midY - halfH, thumbX + halfW, midY + halfH};
    brush_->SetColor(warnAccent ? kColCrimson : (active ? kColTealHi : kColInk));
    renderTarget_->FillRoundedRectangle(sharpRect(thumb, 1.f), brush_);
}

void AppWindow::drawRightWorkspace()
{
    const float wx0 = kLeftColWidth + 52.f;
    const float wx1 = kLogicalWidth - 44.f;

    // Section 1: Voice
    brush_->SetColor(kColInk);
    renderTarget_->DrawTextW(L"Voice", 5, fontHeading_, {wx0, 102.f, 760.f, 136.f}, brush_);

    // Subtle section separator
    brush_->SetColor(kColHairline);
    renderTarget_->DrawLine({wx0, 502.f}, {wx1, 502.f}, brush_, 1.0f);

    // Section 2: Engine & Latency
    brush_->SetColor(kColInk);
    renderTarget_->DrawTextW(L"Engine & Latency", 16, fontHeading_, {wx0, 522.f, 820.f, 556.f}, brush_);

    // Render all 11 minimalist PS5 faders
    const bool budgetTight = settings_.maxLatencyMs < settings_.blockMs * 2.0;
    for (const auto& s : sliders_) {
        const bool warn = (s.id == ControlId::SliderMaxLatency && budgetTight);
        drawSliderRow(s, warn);
    }

    if (budgetTight) {
        if (const auto* s = findSlider(ControlId::SliderMaxLatency)) {
            const wchar_t* warnText = L"Tight (< 2\u00D7 Block)";
            brush_->SetColor(kColCrimson);
            renderTarget_->DrawTextW(warnText, static_cast<UINT32>(wcslen(warnText)), fontCaption_,
                                     {s->cardRect.left + 150.f, s->cardRect.top + 10.f,
                                      s->cardRect.right - 96.f, s->cardRect.top + 36.f}, brush_);
        }
    }

    // F0 Method clean PS5 flat horizontal tab strip
    {
        brush_->SetColor(kColHairline);
        renderTarget_->DrawLine({f0GroupRect_.left, f0GroupRect_.bottom},
                                {f0GroupRect_.right, f0GroupRect_.bottom}, brush_, 1.0f);

        brush_->SetColor(kColSecondary);
        renderTarget_->DrawTextW(L"F0 Method", 9, fontLabel_,
                                 {f0GroupRect_.left + 14.f, f0GroupRect_.top + 6.f,
                                  f0GroupRect_.right - 14.f, f0GroupRect_.top + 32.f}, brush_);

        const ControlId f0Ids[3] = {ControlId::F0Rmvpe, ControlId::F0Fcpe, ControlId::F0Pm};
        const wchar_t* f0Labels[3] = {L"RMVPE", L"FCPE", L"PM"};
        for (int i = 0; i < 3; ++i) {
            for (const auto& b : buttons_) {
                if (b.id != f0Ids[i]) continue;
                const bool selected = (settings_.f0Method == i);
                const bool hov = (hoveredControl_ == b.id);

                if (selected) {
                    brush_->SetColor(kColTealSoft);
                    renderTarget_->FillRoundedRectangle(sharpRect(b.rect, 2.f), brush_);
                    brush_->SetColor(kColTeal);
                    renderTarget_->FillRectangle({b.rect.left, b.rect.bottom - 2.5f, b.rect.right, b.rect.bottom}, brush_);
                } else if (hov) {
                    brush_->SetColor(kColHoverFill);
                    renderTarget_->FillRoundedRectangle(sharpRect(b.rect, 2.f), brush_);
                }
                if (hov) {
                    brush_->SetColor(selected ? kColTealHi : kColFocusRing);
                    renderTarget_->DrawRoundedRectangle(sharpRect(b.rect, 2.f), brush_, 1.3f);
                }

                brush_->SetColor(selected ? kColInk : (hov ? kColSecondary : kColMuted));
                fontBody_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                renderTarget_->DrawTextW(f0Labels[i], static_cast<UINT32>(wcslen(f0Labels[i])), fontBody_, b.rect, brush_);
                fontBody_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            }
        }
    }

    // GPU Priority clean PS5 full-width toggle row
    {
        const bool hov = (hoveredControl_ == ControlId::ToggleGpuPriority);
        if (hov) {
            brush_->SetColor(kColHoverFill);
            renderTarget_->FillRoundedRectangle(sharpRect(gpuRowRect_, 2.f), brush_);
            brush_->SetColor(kColFocusRing);
            renderTarget_->DrawRoundedRectangle(sharpRect(gpuRowRect_, 2.f), brush_, 1.5f);
        } else {
            brush_->SetColor(kColHairline);
            renderTarget_->DrawLine({gpuRowRect_.left, gpuRowRect_.bottom},
                                    {gpuRowRect_.right, gpuRowRect_.bottom}, brush_, 1.0f);
        }

        brush_->SetColor(kColInk);
        renderTarget_->DrawTextW(L"GPU Priority", 12, fontLabel_,
                                 {gpuRowRect_.left + 14.f, gpuRowRect_.top + 8.f,
                                  gpuRowRect_.right - 90.f, gpuRowRect_.top + 34.f}, brush_);

        const std::string rawGpu = worker_.gpuPriorityText();
        const bool gpuHigh = (worker_.status() == rvc::kStatusReady) && settings_.gpuPriority
            && rawGpu.find("HIGH") != std::string::npos;
        const std::wstring gpuText = utf8ToWide(rawGpu);
        brush_->SetColor(gpuHigh ? kColTeal : kColMuted);
        renderTarget_->DrawTextW(gpuText.c_str(), static_cast<UINT32>(gpuText.size()), fontCaption_,
                                 {gpuRowRect_.left + 14.f, gpuRowRect_.top + 34.f,
                                  gpuRowRect_.right - 90.f, gpuRowRect_.bottom - 6.f}, brush_);

        drawSharpToggle(gpuRowRect_.right - 14.f, (gpuRowRect_.top + gpuRowRect_.bottom) * 0.5f,
                        settings_.gpuPriority, hov);
    }

    // Quiet minimalist interaction hint aligned with Preferences bottom
    const wchar_t* hintText = L"Double-click any value to type   \u00B7   Right-click to reset   \u00B7   Scroll wheel to fine-tune";
    brush_->SetColor(kColDim);
    renderTarget_->DrawTextW(hintText, static_cast<UINT32>(wcslen(hintText)), fontCaption_,
                             {wx0 + 14.f, 838.f, wx1, 868.f}, brush_);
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
    const wchar_t* sign = (spec.bipolar && val > 0.0005) ? L"+" : L"";
    if (spec.decimals == 0)
        swprintf_s(buf, L"%ls%.0f%ls", sign, val, spec.unit);
    else if (spec.decimals == 1)
        swprintf_s(buf, L"%ls%.1f%ls", sign, val, spec.unit);
    else if (spec.decimals == 2)
        swprintf_s(buf, L"%ls%.2f%ls", sign, val, spec.unit);
    else
        swprintf_s(buf, L"%ls%.3f%ls", sign, val, spec.unit);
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
        case ControlId::F0Rmvpe:
        case ControlId::F0Fcpe:
        case ControlId::F0Pm: {
            const int method = (b.id == ControlId::F0Fcpe) ? 1 : (b.id == ControlId::F0Pm ? 2 : 0);
            if (settings_.f0Method != method) {
                settings_.f0Method = method;
                worker_.setParameter(rvc::kParamF0Method, static_cast<float>(method));
                markSettingsDirty();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return;
        }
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
        if (y >= s->trackRect.top - 6.f)
            return;
        if (draggingSlider_ != ControlId::None) {
            draggingSlider_ = ControlId::None;
            ReleaseCapture();
        }
        preClickSlider_ = ControlId::None;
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
    closeInlineEdit(true);
    if (auto* s = hitTestSlider(x, y)) {
        setSliderValue(s->id, s->defaultVal, true);
        if (deferredWorkerDirty_)
            commitDeferredWorkerParams();
    }
}

void AppWindow::onMouseWheel(const float x, const float y, const short delta)
{
    closeInlineEdit(true);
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
        if (IsWindowVisible(hwnd_) && !IsIconic(hwnd_))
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

    const float boxW = 96.f;
    const int x = static_cast<int>(std::round(dipToPx(spec.cardRect.right - boxW - 12.f)));
    const int y = static_cast<int>(std::round(dipToPx(spec.cardRect.top + 8.f)));
    const int w = static_cast<int>(std::round(dipToPx(boxW)));
    const int h = static_cast<int>(std::round(dipToPx(28.f)));

    wchar_t initial[64] {};
    const double val = getSliderValue(spec.id);
    if (spec.decimals == 0) swprintf_s(initial, L"%.0f", val);
    else if (spec.decimals == 1) swprintf_s(initial, L"%.1f", val);
    else if (spec.decimals == 2) swprintf_s(initial, L"%.2f", val);
    else swprintf_s(initial, L"%.3f", val);

    inlineEdit_ = CreateWindowExW(0, L"EDIT", initial,
                                  WS_CHILD | WS_VISIBLE | WS_BORDER | ES_RIGHT | ES_AUTOHSCROLL,
                                  x, y, w, h, hwnd_, nullptr, instance_, nullptr);
    if (!inlineEdit_) {
        inlineEditControl_ = ControlId::None;
        return;
    }

    if (inlineEditFont_) DeleteObject(inlineEditFont_);
    inlineEditFont_ = CreateFontW(-static_cast<int>(std::round(dipToPx(16.5f))), 0, 0, 0,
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
