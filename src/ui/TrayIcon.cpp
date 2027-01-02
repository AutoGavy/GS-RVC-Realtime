#include "ui/TrayIcon.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace gs {
namespace {

struct Rgba {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};

Rgba stateAccent(const TrayVisualState state)
{
    switch (state) {
    case TrayVisualState::Loading: return {56, 198, 232, 255};  // Luminous Ice-Cyan
    case TrayVisualState::Ready:   return {28, 200, 174, 255};  // Sony Studio Cyan-Teal
    case TrayVisualState::Error:   return {217, 59, 72, 255};   // Refined Crimson
    case TrayVisualState::Off:
    default:                       return {138, 155, 161, 255}; // Cool Titanium Silver
    }
}

void blendPixel(uint32_t* pixels, const int size, const int x, const int y,
                const Rgba color, float alpha)
{
    if (x < 0 || y < 0 || x >= size || y >= size || alpha <= 0.0f)
        return;
    alpha = std::clamp(alpha, 0.0f, 1.0f) * (color.a / 255.0f);
    uint32_t& dst = pixels[y * size + x];
    const float db = static_cast<float>(dst & 0xFF);
    const float dg = static_cast<float>((dst >> 8) & 0xFF);
    const float dr = static_cast<float>((dst >> 16) & 0xFF);
    const float da = static_cast<float>((dst >> 24) & 0xFF) / 255.0f;

    const float outA = alpha + da * (1.0f - alpha);
    if (outA <= 1e-5f) {
        dst = 0;
        return;
    }
    const float outR = (color.r * alpha + dr * da * (1.0f - alpha)) / outA;
    const float outG = (color.g * alpha + dg * da * (1.0f - alpha)) / outA;
    const float outB = (color.b * alpha + db * da * (1.0f - alpha)) / outA;
    const auto clampByte = [](float v) -> uint32_t {
        return static_cast<uint32_t>(std::clamp(std::round(v), 0.0f, 255.0f));
    };
    dst = (clampByte(outA * 255.0f) << 24)
        | (clampByte(outR) << 16)
        | (clampByte(outG) << 8)
        | clampByte(outB);
}

} // namespace

HICON TrayIcon::createStatusIcon(const TrayVisualState state, const int sizePx)
{
    BITMAPV5HEADER bi {};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = sizePx;
    bi.bV5Height = -sizePx;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HBITMAP colorBmp = CreateDIBSection(screenDc, reinterpret_cast<BITMAPINFO*>(&bi),
                                        DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screenDc);
    if (!colorBmp || !bits) {
        if (colorBmp) DeleteObject(colorBmp);
        return nullptr;
    }

    auto* pixels = static_cast<uint32_t*>(bits);
    std::memset(pixels, 0, static_cast<std::size_t>(sizePx) * sizePx * sizeof(uint32_t));

    const float cx = (sizePx - 1) * 0.5f;
    const float cy = (sizePx - 1) * 0.5f;
    const float half = sizePx * 0.45f;
    const float corner = sizePx * 0.08f;
    const float ringOuter = sizePx * 0.30f;
    const float ringInner = sizePx * 0.21f;
    const float coreRadius = sizePx * 0.095f;

    const Rgba border {52, 71, 77, 255};
    const Rgba accent = stateAccent(state);

    for (int y = 0; y < sizePx; ++y) {
        const float t = static_cast<float>(y) / std::max(1, sizePx - 1);
        const Rgba bg {
            static_cast<uint8_t>(22.f - 10.f * t),
            static_cast<uint8_t>(30.f - 14.f * t),
            static_cast<uint8_t>(33.f - 15.f * t),
            255
        };
        for (int x = 0; x < sizePx; ++x) {
            const float dx = std::abs(x - cx) - (half - corner);
            const float dy = std::abs(y - cy) - (half - corner);
            const float sdf = std::sqrt(std::max(dx, 0.f) * std::max(dx, 0.f)
                                        + std::max(dy, 0.f) * std::max(dy, 0.f))
                + std::min(std::max(dx, dy), 0.f) - corner;

            const float bgCov = std::clamp(0.6f - sdf, 0.0f, 1.0f);
            if (bgCov > 0.0f) {
                blendPixel(pixels, sizePx, x, y, bg, bgCov);
                const float borderCov = std::clamp(1.1f - std::abs(sdf + 0.8f), 0.0f, 1.0f);
                if (borderCov > 0.0f)
                    blendPixel(pixels, sizePx, x, y, border, borderCov * 0.85f);
            }

            const float d = std::sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
            const float outerCov = std::clamp(ringOuter + 0.6f - d, 0.0f, 1.0f);
            const float innerCut = std::clamp(d - (ringInner - 0.6f), 0.0f, 1.0f);
            const float ringCov = std::min(outerCov, innerCut);
            if (ringCov > 0.0f)
                blendPixel(pixels, sizePx, x, y, accent, ringCov);

            if (state != TrayVisualState::Off) {
                const float coreCov = std::clamp(coreRadius + 0.6f - d, 0.0f, 1.0f);
                if (coreCov > 0.0f)
                    blendPixel(pixels, sizePx, x, y, accent, coreCov);
            }
        }
    }

    HBITMAP maskBmp = CreateBitmap(sizePx, sizePx, 1, 1, nullptr);
    ICONINFO ii {};
    ii.fIcon = TRUE;
    ii.hbmColor = colorBmp;
    ii.hbmMask = maskBmp;
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(colorBmp);
    if (maskBmp) DeleteObject(maskBmp);
    return icon;
}

TrayIcon::TrayIcon()
{
    for (int i = 0; i < 4; ++i) {
        const auto s = static_cast<TrayVisualState>(i);
        iconsSmall_[i] = createStatusIcon(s, 32);
        iconsLarge_[i] = createStatusIcon(s, 64);
    }
    currentIcon_ = iconsSmall_[0];
}

TrayIcon::~TrayIcon()
{
    destroy();
    for (int i = 0; i < 4; ++i) {
        if (iconsSmall_[i]) DestroyIcon(iconsSmall_[i]);
        if (iconsLarge_[i]) DestroyIcon(iconsLarge_[i]);
    }
}

bool TrayIcon::create(HWND hwnd)
{
    hwnd_ = hwnd;
    nid_ = {};
    nid_.cbSize = sizeof(NOTIFYICONDATAW);
    nid_.hWnd = hwnd_;
    nid_.uID = 1;
    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid_.uCallbackMessage = kTrayCallbackMsg;
    nid_.hIcon = iconsSmall_[0];
    wcsncpy_s(nid_.szTip, L"GS RVC Realtime - Engine Off", _TRUNCATE);

    created_ = Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE;
    if (created_) {
        nid_.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid_);
        applyWindowIcons(TrayVisualState::Off);
    }
    return created_;
}

void TrayIcon::recreate()
{
    if (!hwnd_)
        return;
    created_ = Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE;
    if (created_) {
        nid_.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid_);
    }
}

void TrayIcon::destroy()
{
    if (created_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        created_ = false;
    }
}

void TrayIcon::applyWindowIcons(const TrayVisualState state)
{
    if (!hwnd_)
        return;
    const int idx = std::clamp(static_cast<int>(state), 0, 3);
    SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(iconsSmall_[idx]));
    SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(iconsLarge_[idx]));
}

void TrayIcon::update(const TrayVisualState state, const std::wstring& tooltip)
{
    if (state == lastState_ && tooltip == lastTip_)
        return;
    const bool stateChanged = (state != lastState_);
    lastState_ = state;
    lastTip_ = tooltip;

    const int idx = std::clamp(static_cast<int>(state), 0, 3);
    currentIcon_ = iconsSmall_[idx];
    nid_.hIcon = currentIcon_;
    wcsncpy_s(nid_.szTip, tooltip.c_str(), _TRUNCATE);

    if (created_)
        Shell_NotifyIconW(NIM_MODIFY, &nid_);
    if (stateChanged)
        applyWindowIcons(state);
}

void TrayIcon::showContextMenu(const bool windowVisible, const bool engineOn,
                               const bool passthroughOn, const bool autoStartOn)
{
    if (!hwnd_)
        return;
    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;

    AppendMenuW(menu, MF_STRING, kMenuOpen,
                windowVisible ? L"Hide Control Panel" : L"Open Control Panel");
    AppendMenuW(menu, MF_STRING | (engineOn ? MF_CHECKED : 0), kMenuToggleEngine,
                engineOn ? L"RVC Engine: ACTIVE (Turn Off)" : L"RVC Engine: STANDBY (Turn On)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (passthroughOn ? MF_CHECKED : 0), kMenuTogglePassthrough,
                L"Dry Passthrough When Off");
    AppendMenuW(menu, MF_STRING | (autoStartOn ? MF_CHECKED : 0), kMenuToggleAutoStart,
                L"Auto-Start Engine on Launch");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuExit, L"Exit GS RVC Realtime");

    SetMenuDefaultItem(menu, kMenuOpen, FALSE);
    POINT pt {};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

} // namespace gs
