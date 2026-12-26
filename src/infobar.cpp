#include "infobar.hpp"

#include <windowsx.h>

#include <algorithm>

#include "anim.hpp"
#include "i18n.hpp"
#include "icons.hpp"

namespace nc {
namespace {

constexpr wchar_t kClass[] = L"NC_Infobar";
constexpr UINT_PTR kDismissTimer = 1;

COLORREF toColor(const Rgba &c) { return RGB(c.r, c.g, c.b); }

// COLORREF is 0x00BBGGRR, a 32 bpp BI_RGB DIB pixel is 0x00RRGGBB; comparing them
// directly made the ink diagnostic report the whole box (exactly w*h).
uint32_t dibPixel(COLORREF colour) {
    return (static_cast<uint32_t>(GetRValue(colour)) << 16) |
           (static_cast<uint32_t>(GetGValue(colour)) << 8) |
           static_cast<uint32_t>(GetBValue(colour));
}

Rgba blend(const Rgba &foreground, const Rgba &background) {
    if (foreground.a >= 255) return foreground;
    if (foreground.a <= 0) return background;
    const int a = foreground.a;
    auto mix = [a](uint8_t f, uint8_t b) {
        return static_cast<uint8_t>((f * a + b * (255 - a) + 127) / 255);
    };
    return Rgba{mix(foreground.r, background.r), mix(foreground.g, background.g),
                mix(foreground.b, background.b), 255};
}

HFONT toastFont(int sizePx, int dpi) {
    static HFONT font = nullptr;
    static int cached = 0;
    const int key = sizePx * 1000 + dpi;
    if (font && cached == key) return font;
    if (font) DeleteObject(font);
    font = CreateFontW(-MulDiv(sizePx, dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, uiFontFamily());
    cached = key;
    return font;
}

}  // namespace

void Infobar::show(HWND owner, InfobarSeverity severity, const std::wstring &message) {
    owner_ = owner;
    severity_ = severity;
    message_ = message;
    if (!window_) {
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.style = CS_DROPSHADOW;
            wc.lpfnWndProc = &Infobar::windowProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = kClass;
            RegisterClassExW(&wc);
            registered = true;
        }
        window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, kClass, L"",
                                  WS_POPUP | WS_CLIPSIBLINGS, 0, 0, 0, 0, owner, nullptr,
                                  GetModuleHandleW(nullptr), this);
        if (!window_) return;
    }
    reposition();
    nc::preparePopupFade(window_, 40);
    ShowWindow(window_, SW_SHOWNOACTIVATE);
    SetWindowPos(window_, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    InvalidateRect(window_, nullptr, TRUE);
    nc::startPopupFade(window_, 130, MulDiv(8, dpi_, 96), 255);
    KillTimer(window_, kDismissTimer);
    const int timeout = severity_ == InfobarSeverity::Error
                            ? 15000
                            : severity_ == InfobarSeverity::Warning ? 12000 : 10000;
    SetTimer(window_, kDismissTimer, static_cast<UINT>(timeout), nullptr);
}

void Infobar::hide() {
    if (!window_) return;
    KillTimer(window_, kDismissTimer);
    nc::stopPopupFade(window_);
    ShowWindow(window_, SW_HIDE);
}

void Infobar::reposition() {
    if (!window_ || !owner_) return;
    RECT client{};
    GetClientRect(owner_, &client);
    POINT origin{0, 0};
    ClientToScreen(owner_, &origin);

    const int margin = MulDiv(theme_.toastMargin, dpi_, 96);
    const int right = client.right - MulDiv(theme_.toastRight, dpi_, 96) - margin;
    const int bottom = client.bottom - MulDiv(theme_.toastBottom, dpi_, 96) - margin;
    width_ = std::max(1, std::min<int>(MulDiv(theme_.toastMaxWidth, dpi_, 96),
                                       static_cast<int>(client.right) - margin * 2));
    height_ = MulDiv(theme_.toastPaddingY * 2 + theme_.toastMessageLineHeight, dpi_, 96);
    SetWindowPos(window_, nullptr, origin.x + right - width_, origin.y + bottom - height_,
                 width_, height_, SWP_NOZORDER | SWP_NOACTIVATE);
    HRGN region = CreateRoundRectRgn(0, 0, width_ + 1, height_ + 1,
                                     MulDiv(theme_.toastRadius, dpi_, 96) * 2,
                                     MulDiv(theme_.toastRadius, dpi_, 96) * 2);
    SetWindowRgn(window_, region, TRUE);
}

void Infobar::paint(HDC dc) {
    RECT client{0, 0, width_, height_};
    HDC mem = CreateCompatibleDC(dc);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width_;
    info.bmiHeader.biHeight = -height_;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap) {
        DeleteDC(mem);
        return;
    }
    HGDIOBJ oldBitmap = SelectObject(mem, bitmap);

    HBRUSH background = CreateSolidBrush(toColor(theme_.notificationBackground));
    FillRect(mem, &client, background);
    DeleteObject(background);
    SetBkMode(mem, TRANSPARENT);

    unsigned codepoint = 0xEA74;  // codicon info
    Rgba iconColour = theme_.notificationInfoIcon;
    if (severity_ == InfobarSeverity::Error) {
        codepoint = 0xEA87;
        iconColour = theme_.notificationErrorIcon;
    } else if (severity_ == InfobarSeverity::Warning) {
        codepoint = 0xEA6C;
        iconColour = theme_.notificationWarningIcon;
    }

    const int padX = MulDiv(theme_.toastPaddingX, dpi_, 96);
    const int iconMargin = MulDiv(theme_.toastIconMargin, dpi_, 96);
    const int iconSize = MulDiv(theme_.toastIconSize, dpi_, 96);
    const int iconLeft = padX + iconMargin;
    RECT iconBox{iconLeft, (height_ - iconSize) / 2, iconLeft + iconSize,
                 (height_ - iconSize) / 2 + iconSize};
    drawCodiconGlyph(mem, assetDir_, codepoint, theme_.toastIconFontSize, dpi_, iconColour,
                     iconBox);

    const int closeSize = MulDiv(22, dpi_, 96);
    closeRect_ = RECT{width_ - padX - closeSize, (height_ - closeSize) / 2,
                      width_ - padX, (height_ - closeSize) / 2 + closeSize};
    const int textLeft = iconBox.right + iconMargin + MulDiv(2, dpi_, 96);
    RECT text{textLeft, 0, closeRect_.left - MulDiv(4, dpi_, 96), height_};
    HGDIOBJ oldFont = SelectObject(mem, toastFont(theme_.toastMessageFontSize, dpi_));
    SetTextColor(mem, toColor(theme_.notificationForeground));
    DrawTextW(mem, message_.c_str(), -1, &text,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(mem, oldFont);

    if (hoverClose_) {
        RECT closeBox = closeRect_;
        InflateRect(&closeBox, -MulDiv(3, dpi_, 96), -MulDiv(3, dpi_, 96));
        drawCodiconGlyph(mem, assetDir_, 0xEA76 /* codicon close */, 16, dpi_,
                         blend(theme_.notificationForeground, theme_.notificationBackground),
                         closeBox);
    }
    HPEN borderPen = CreatePen(PS_SOLID, 1, toColor(theme_.notificationBorder));
    HGDIOBJ oldPen = SelectObject(mem, borderPen);
    HGDIOBJ oldBrush = SelectObject(mem, GetStockObject(NULL_BRUSH));
    const int radius = MulDiv(theme_.toastRadius, dpi_, 96) * 2;
    RoundRect(mem, client.left, client.top, client.right, client.bottom, radius, radius);
    SelectObject(mem, oldBrush);
    SelectObject(mem, oldPen);
    DeleteObject(borderPen);

    inkPixels_ = 0;
    const uint32_t backgroundPixel = dibPixel(toColor(theme_.notificationBackground));
    auto *pixels = static_cast<uint32_t *>(bits);
    if (pixels) {
        for (int i = 0; i < width_ * height_; ++i) {
            if ((pixels[i] & 0x00FFFFFFu) != backgroundPixel) ++inkPixels_;
        }
    }
    BitBlt(dc, 0, 0, width_, height_, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(mem);
}

LRESULT CALLBACK Infobar::windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto *self = reinterpret_cast<Infobar *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        self = reinterpret_cast<Infobar *>(
            reinterpret_cast<CREATESTRUCTW *>(lParam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->window_ = hwnd;
        return TRUE;
    }
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    return self->handle(msg, wParam, lParam);
}

LRESULT Infobar::handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(window_, &ps);
            paint(dc);
            EndPaint(window_, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const bool over = PtInRect(&closeRect_, point) != 0;
            if (over != hoverClose_) {
                hoverClose_ = over;
                InvalidateRect(window_, nullptr, FALSE);
            }
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window_, 0};
            TrackMouseEvent(&track);
            SetCursor(LoadCursorW(nullptr, over ? IDC_HAND : IDC_ARROW));
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                POINT point{};
                GetCursorPos(&point);
                ScreenToClient(window_, &point);
                SetCursor(LoadCursorW(nullptr, PtInRect(&closeRect_, point) ? IDC_HAND
                                                                           : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_MOUSELEAVE:
            if (hoverClose_) {
                hoverClose_ = false;
                InvalidateRect(window_, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (PtInRect(&closeRect_, point)) {
                hide();
                return 0;
            }
            break;
        }
        case WM_TIMER:
            if (wParam == kDismissTimer) {
                hide();
                return 0;
            }
            break;
        case WM_CLOSE:
            hide();
            return 0;
        default:
            break;
    }
    return DefWindowProcW(window_, msg, wParam, lParam);
}

}  // namespace nc
