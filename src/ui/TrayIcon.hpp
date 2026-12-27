#pragma once

#include <windows.h>
#include <shellapi.h>

#include <string>

namespace gs {

enum class TrayVisualState {
    Off = 0,
    Loading,
    Ready,
    Error
};

class TrayIcon {
public:
    static constexpr UINT kTrayCallbackMsg = WM_APP + 10;

    static constexpr UINT kMenuOpen = 1001;
    static constexpr UINT kMenuToggleEngine = 1002;
    static constexpr UINT kMenuTogglePassthrough = 1003;
    static constexpr UINT kMenuToggleAutoStart = 1004;
    static constexpr UINT kMenuExit = 1005;

    TrayIcon();
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool create(HWND hwnd);
    void destroy();
    void recreate();

    void update(TrayVisualState state, const std::wstring& tooltip);
    void showContextMenu(bool windowVisible, bool engineOn, bool passthroughOn, bool autoStartOn);

    HICON currentIcon() const noexcept { return currentIcon_; }
    static HICON createStatusIcon(TrayVisualState state, int sizePx);

private:
    void applyWindowIcons(TrayVisualState state);

    HWND hwnd_ = nullptr;
    NOTIFYICONDATAW nid_ {};
    bool created_ = false;
    TrayVisualState lastState_ = static_cast<TrayVisualState>(-1);
    std::wstring lastTip_;

    HICON iconsSmall_[4] {};
    HICON iconsLarge_[4] {};
    HICON currentIcon_ = nullptr;
};

} // namespace gs
