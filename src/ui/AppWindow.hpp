#pragma once

#include "audio/WasapiEngine.hpp"
#include "core/Settings.hpp"
#include "core/WorkerClient.hpp"
#include "ui/TrayIcon.hpp"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <chrono>
#include <string>
#include <vector>

namespace gs {

class AppWindow {
public:
    static constexpr const wchar_t* kWindowClassName = L"GSRVCRealtimeMainWindow";
    static constexpr UINT kMsgActivateExisting = WM_APP + 20;

    AppWindow(rvc::WorkerClient& worker, WasapiEngine& audio, AppSettings& settings);
    ~AppWindow();

    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    bool create(HINSTANCE instance, bool startMinimized, bool forceAutoStart, bool disableAutoStart);
    void showAndActivate();
    void hideToTray();
    void requestExit();
    HWND hwnd() const noexcept { return hwnd_; }

private:
    enum class ControlId {
        None = 0,
        InputDevice,
        OutputDevice,
        RefreshDevices,
        OffPassthrough,
        AutoStartEngine,
        MinimizeToTray,
        StartAtLogin,
        BrowseRvcRoot,
        BrowsePython,
        BrowseModel,
        BrowseIndex,
        ClearIndex,
        SliderPitch,
        SliderFormant,
        SliderIndex,
        SliderRmsMix,
        SliderGate,
        SliderMix,
        SliderBlock,
        SliderCrossfade,
        SliderContext,
        SliderMaxLatency,
        ToggleGpuPriority,
        F0Method,
        SliderOutputGain,
        ToggleEngine
    };

    struct SliderSpec {
        ControlId id;
        const wchar_t* label;
        const wchar_t* unit;
        double minVal;
        double maxVal;
        double step;
        double defaultVal;
        int decimals;
        bool deferredWorkerCommit;
        D2D1_RECT_F cardRect {};
        D2D1_RECT_F trackRect {};
    };

    struct ButtonRect {
        ControlId id;
        D2D1_RECT_F rect {};
    };

    static LRESULT CALLBACK staticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK inlineEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT wndProc(UINT msg, WPARAM wParam, LPARAM lParam);

    bool initDeviceIndependentResources();
    bool ensureRenderTarget();
    void discardRenderTarget();
    void buildLayout();
    void render();

    void drawHeader();
    void drawAudioCard();
    void drawPathsSection();
    void drawSliders();
    void drawOverloadSection();
    void drawBottomBar();
    void drawPillToggle(const D2D1_RECT_F& rect, const wchar_t* label, bool on, bool hovered, bool accentRed = false);
    void drawLevelMeter(const D2D1_RECT_F& rect, float level);

    void onTimer();
    void updateTimerCadence();
    void onMouseMove(float x, float y);
    void onLButtonDown(float x, float y);
    void onLButtonDblClick(float x, float y);
    void onLButtonUp();
    void onRButtonUp(float x, float y);
    void onMouseWheel(float x, float y, short delta);
    void onCommand(UINT cmdId);

    SliderSpec* findSlider(ControlId id);
    SliderSpec* hitTestSlider(float x, float y);
    ControlId hitTestControl(float x, float y);
    double getSliderValue(ControlId id) const;
    void setSliderValue(ControlId id, double value, bool immediateWorkerCommit);
    std::wstring formatSliderValue(const SliderSpec& spec, double val) const;

    void openInlineEdit(const SliderSpec& spec);
    void closeInlineEdit(bool commit);

    void refreshDevices();
    void showDeviceMenu(bool isInput, const D2D1_RECT_F& anchor);
    void showF0Menu(const D2D1_RECT_F& anchor);
    void pickRvcRoot();
    void pickPython();
    void pickModel();
    void pickIndex();
    void clearIndex();

    void syncAllToBackends();
    void revalidateIfEngineActive();
    void commitDeferredWorkerParams();
    void setEngineEnabled(bool enabled);
    void markSettingsDirty();
    void flushSettings(bool force = false);
    void captureWindowPosition();

    std::wstring displayInputName() const;
    std::wstring displayOutputName() const;
    static std::wstring filePartWide(const std::string& utf8Path);

    float dipToPx(float dip) const noexcept { return dip * uiScale_ * (dpi_ / 96.0f); }
    float pxToDip(int px) const noexcept { return static_cast<float>(px) * (96.0f / dpi_) / uiScale_; }

    rvc::WorkerClient& worker_;
    WasapiEngine& audio_;
    AppSettings& settings_;
    TrayIcon tray_;

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND inlineEdit_ = nullptr;
    WNDPROC oldEditProc_ = nullptr;
    ControlId inlineEditControl_ = ControlId::None;
    HFONT inlineEditFont_ = nullptr;

    UINT dpi_ = 96;
    UINT taskbarCreatedMsg_ = 0;
    bool exiting_ = false;
    bool engineRequested_ = false;

    // Direct2D / DirectWrite
    ID2D1Factory* d2dFactory_ = nullptr;
    ID2D1HwndRenderTarget* renderTarget_ = nullptr;
    ID2D1SolidColorBrush* brush_ = nullptr;
    IDWriteFactory* dwriteFactory_ = nullptr;
    IDWriteTextFormat* fontTitle_ = nullptr;
    IDWriteTextFormat* fontSub_ = nullptr;
    IDWriteTextFormat* fontLabel_ = nullptr;
    IDWriteTextFormat* fontValue_ = nullptr;
    IDWriteTextFormat* fontValueCenter_ = nullptr;
    IDWriteTextFormat* fontPath_ = nullptr;
    IDWriteTextFormat* fontStatus_ = nullptr;
    IDWriteTextFormat* fontPill_ = nullptr;
    IDWriteTextFormat* fontButton_ = nullptr;

    // Layout geometry
    static constexpr float kLogicalWidth = 820.0f;
    static constexpr float kLogicalHeight = 652.0f;
    float uiScale_ = 1.0f;
    std::vector<SliderSpec> sliders_;
    std::vector<ButtonRect> buttons_;
    D2D1_RECT_F inputMeterRect_ {};
    D2D1_RECT_F outputMeterRect_ {};
    D2D1_RECT_F audioStatusRect_ {};
    D2D1_RECT_F pathValueRects_[4] {};
    D2D1_RECT_F pathDetailRect_ {};
    D2D1_RECT_F gpuStatusRect_ {};
    D2D1_RECT_F latencyHintRect_ {};

    // Interaction state
    ControlId hoveredControl_ = ControlId::None;
    ControlId draggingSlider_ = ControlId::None;
    ControlId preClickSlider_ = ControlId::None;
    double preClickValue_ = 0.0;
    bool mouseTracked_ = false;
    bool settingsDirty_ = false;
    bool settingsSaveFailed_ = false;
    bool deferredWorkerDirty_ = false;
    std::chrono::steady_clock::time_point settingsSaveDue_ {};
    std::chrono::steady_clock::time_point deferredWorkerDue_ {};

    // Live UI telemetry (smoothed for rendering + dirty-tracking for zero idle repaints)
    std::vector<AudioDeviceInfo> inputDevices_;
    std::vector<AudioDeviceInfo> outputDevices_;
    AudioTelemetry lastAudioTelemetry_ {};
    float smoothInMeter_ = 0.0f;
    float smoothOutMeter_ = 0.0f;
    int lastRenderedWorkerStatus_ = -1;
    int lastRenderedInferMs_ = -1;
    int lastRenderedAgeMs_ = -1;
    int lastRenderedDrop_ = -1;
    std::string lastRenderedWorkerText_;
    std::string lastRenderedGpuText_;
    std::wstring lastRenderedAudioText_;
    bool lastRenderedAudioActive_ = false;
    std::string validationMessage_;
    UINT_PTR timerId_ = 0;
    UINT currentTimerMs_ = 0;
};

} // namespace gs
