#include "vcdialog.hpp"

#include <windowsx.h>

#include <algorithm>
#include <map>

#include "anim.hpp"
#include "i18n.hpp"
#include "icons.hpp"

namespace nc {
namespace {

constexpr wchar_t kBoxClass[] = L"NC_VcDialog";
constexpr wchar_t kScrimClass[] = L"NC_VcDialogScrim";

COLORREF toColor(const Rgba &c) { return RGB(c.r, c.g, c.b); }

// A COLORREF is 0x00BBGGRR; a 32 bpp BI_RGB DIB pixel is 0x00RRGGBB. Comparing
// the two directly made the ink diagnostic count every pixel in the box (it
// reported exactly w*h), i.e. it proved nothing.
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

HFONT dlgFont(int sizePx, int dpi, int weight = FW_NORMAL) {
    static std::map<int, HFONT> cache;
    const int key = sizePx * 100000 + dpi * 10 + weight;
    auto found = cache.find(key);
    if (found != cache.end()) return found->second;
    HFONT font = CreateFontW(-MulDiv(sizePx, dpi, 96), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, uiFontFamily());
    cache[key] = font;
    return font;
}

void fillRound(HDC dc, const RECT &rect, COLORREF colour, int radius) {
    if (rect.right <= rect.left || rect.bottom <= rect.top) return;
    HBRUSH brush = CreateSolidBrush(colour);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius * 2, radius * 2);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(brush);
}

void frameRect(HDC dc, const RECT &rect, COLORREF colour) {
    HBRUSH brush = CreateSolidBrush(colour);
    FrameRect(dc, &rect, brush);
    DeleteObject(brush);
}

void frameRound(HDC dc, const RECT &rect, COLORREF colour, int radius) {
    if (rect.right <= rect.left || rect.bottom <= rect.top) return;
    HPEN pen = CreatePen(PS_SOLID, 1, colour);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius * 2, radius * 2);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

int measureHeight(HDC dc, HFONT font, const std::wstring &text, int width) {
    if (text.empty()) return 0;
    HGDIOBJ old = SelectObject(dc, font);
    RECT box{0, 0, width, 0};
    DrawTextW(dc, text.c_str(), -1, &box, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX |
                                          DT_CALCRECT | DT_EDITCONTROL);
    SelectObject(dc, old);
    return box.bottom - box.top;
}

int measureWidth(HDC dc, HFONT font, const std::wstring &text) {
    HGDIOBJ old = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
    SelectObject(dc, old);
    return size.cx;
}

}  // namespace

void VcDialog::setChoices(std::vector<DialogChoice> choices, bool multiSelect) {
    choices_ = std::move(choices);
    multiSelect_ = multiSelect;
    choicesPending_ = true;
    choiceRects_.assign(choices_.size(), RECT{});
    focusedChoice_ = choices_.empty() ? -1 : 0;
}

int VcDialog::showModal(HWND owner, const std::wstring &message, const std::wstring &detail,
                        DialogIcon icon, const std::vector<DialogButton> &buttons, int defaultId,
                        int cancelId) {
    if (visible()) return cancelId;
    owner_ = owner;
    message_ = message;
    detail_ = detail;
    icon_ = icon;
    buttons_ = buttons;
    defaultId_ = defaultId;
    cancelId_ = cancelId;
    done_ = false;
    result_ = cancelId;
    hover_ = pressed_ = -1;
    buttonRects_.assign(buttons_.size(), RECT{});
    // setChoices() applies to exactly one showModal(); a later plain dialog must
    // not inherit the previous question's rows.
    if (!choicesPending_) {
        choices_.clear();
        multiSelect_ = false;
        focusedChoice_ = -1;
    }
    choicesPending_ = false;
    choiceRects_.assign(choices_.size(), RECT{});
    if (focusedChoice_ < 0 && !choices_.empty()) focusedChoice_ = 0;

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW box{};
        box.cbSize = sizeof(box);
        box.style = CS_DROPSHADOW;
        box.lpfnWndProc = &VcDialog::windowProc;
        box.hInstance = GetModuleHandleW(nullptr);
        box.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        box.lpszClassName = kBoxClass;
        RegisterClassExW(&box);

        WNDCLASSEXW scrim{};
        scrim.cbSize = sizeof(scrim);
        scrim.lpfnWndProc = &VcDialog::scrimProc;
        scrim.hInstance = GetModuleHandleW(nullptr);
        scrim.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        scrim.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        scrim.lpszClassName = kScrimClass;
        RegisterClassExW(&scrim);
        registered = true;
    }

    // The scrim covers the owner's client area (the window is frameless, so that
    // is the whole visible window) and dims it exactly like .dimmed { rgba(0,0,0,.3) }.
    RECT client{};
    GetClientRect(owner ? owner : GetDesktopWindow(), &client);
    POINT origin{client.left, client.top};
    if (owner) ClientToScreen(owner, &origin);
    const int scrimW = client.right - client.left;
    const int scrimH = client.bottom - client.top;
    scrim_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW, kScrimClass, L"",
                             WS_POPUP | WS_CLIPSIBLINGS, origin.x, origin.y, scrimW, scrimH,
                             owner, nullptr, GetModuleHandleW(nullptr), this);
    if (scrim_) {
        SetLayeredWindowAttributes(scrim_, RGB(0, 0, 0), 77, LWA_ALPHA);
    }

    // Measure with the final font before creating the window, so the box has its
    // final size on the first paint (no resize flash).
    box_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW, kBoxClass, L"", WS_POPUP, 0, 0, 0, 0, owner,
                           nullptr, GetModuleHandleW(nullptr), this);
    if (!box_) {
        if (scrim_) DestroyWindow(scrim_);
        scrim_ = nullptr;
        return cancelId;
    }
    layout();

    const int x = origin.x + std::max(0, (scrimW - width_) / 2);
    const int y = origin.y + std::max(0, (scrimH - height_) / 2);
    SetWindowPos(box_, HWND_TOP, x, y, width_, height_, SWP_NOACTIVATE);
    HRGN region = CreateRoundRectRgn(0, 0, width_ + 1, height_ + 1,
                                     MulDiv(theme_.dialogRadius, dpi_, 96) * 2,
                                     MulDiv(theme_.dialogRadius, dpi_, 96) * 2);
    SetWindowRgn(box_, region, TRUE);

    if (owner_) EnableWindow(owner_, FALSE);
    if (scrim_) nc::preparePopupFade(scrim_, 1);
    nc::preparePopupFade(box_, 40);
    if (scrim_) ShowWindow(scrim_, SW_SHOWNOACTIVATE);
    ShowWindow(box_, SW_SHOW);
    SetForegroundWindow(box_);
    SetFocus(box_);
    if (scrim_) nc::startPopupFade(scrim_, 120, 0, 77);
    nc::startPopupFade(box_, 120, 0, 255);
    if (autoCloseMs_ > 0) SetTimer(box_, 1, static_cast<UINT>(autoCloseMs_), nullptr);

    MSG msg{};
    BOOL got = 0;
    while (!done_ && (got = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));

    if (box_) {
        DestroyWindow(box_);
        box_ = nullptr;
    }
    if (scrim_) {
        DestroyWindow(scrim_);
        scrim_ = nullptr;
    }
    if (owner_) {
        EnableWindow(owner_, TRUE);
        SetForegroundWindow(owner_);
        SetActiveWindow(owner_);
    }
    owner_ = nullptr;
    return done_ ? result_ : cancelId;
}

void VcDialog::layout() {
    if (!box_) return;
    HDC dc = GetDC(box_);
    const HFONT messageFont = dlgFont(theme_.dialogMessageFontSize, dpi_);
    const HFONT detailFont = dlgFont(theme_.dialogDetailFontSize, dpi_);
    const HFONT buttonFont = dlgFont(theme_.dialogButtonFontSize, dpi_);

    RECT ownerClient{};
    GetClientRect(owner_ ? owner_ : GetDesktopWindow(), &ownerClient);
    const int maxWidth = std::max(320, static_cast<int>((ownerClient.right - ownerClient.left) *
                                                        0.9));
    const int pad = MulDiv(theme_.dialogPadding, dpi_, 96);
    const int rowPad = MulDiv(theme_.dialogMessageRowPaddingX, dpi_, 96);
    const int iconSize = icon_ == DialogIcon::None ? 0 : MulDiv(theme_.dialogIconSize, dpi_, 96);
    const int textInset = iconSize > 0 ? MulDiv(theme_.dialogTextInset, dpi_, 96) : 0;
    const int textLeft = pad + rowPad + iconSize + textInset;

    // Natural width: the widest unsplit line plus the fixed 10 px scrim margins.
    int natural = MulDiv(theme_.dialogMinWidth, dpi_, 96);
    natural = std::max(natural, measureWidth(dc, messageFont, message_) + textLeft + pad);
    natural = std::max(natural, measureWidth(dc, detailFont, detail_) + textLeft + pad);
    const int choiceCheck = MulDiv(16, dpi_, 96);
    const int choiceGap = MulDiv(8, dpi_, 96);
    const int choiceDescGap = MulDiv(12, dpi_, 96);
    for (const DialogChoice &choice : choices_) {
        const int labelWidth = measureWidth(dc, messageFont, choice.label);
        const int descriptionWidth =
            choice.description.empty()
                ? 0
                : measureWidth(dc, detailFont, choice.description) + choiceDescGap;
        natural = std::max(natural, textLeft + choiceCheck + choiceGap + labelWidth +
                                     descriptionWidth + pad);
    }
    width_ = std::min(maxWidth, natural);

    const int textWidth = std::max(1, width_ - textLeft - pad);
    const int messageHeight =
        std::max(MulDiv(theme_.dialogMessageMinHeight, dpi_, 96),
                 measureHeight(dc, messageFont, message_, textWidth));
    const int detailGap =
        detail_.empty() ? 0 : MulDiv(theme_.dialogMessageGap, dpi_, 96);
    const int detailTextHeight =
        detail_.empty() ? 0 : measureHeight(dc, detailFont, detail_, textWidth);
    const int contentHeight =
        std::max(iconSize, messageHeight + detailGap + detailTextHeight);

    // Choice rows sit between the text block and the button row. Each row is one
    // line: a 16 px checkbox, the label, then the description in the dim colour.
    const int choiceRowHeight = std::max(MulDiv(theme_.listRowHeight, dpi_, 96),
                                         MulDiv(theme_.dialogButtonFontSize + 8, dpi_, 96));
    const int choiceBlockHeight =
        choices_.empty() ? 0
                         : static_cast<int>(choices_.size()) * choiceRowHeight +
                               MulDiv(theme_.dialogMessageGap, dpi_, 96);

    const int buttonPadX = MulDiv(theme_.dialogButtonPaddingX, dpi_, 96);
    const int buttonPadY = MulDiv(theme_.dialogButtonPaddingY, dpi_, 96);
    const int buttonMarginX = MulDiv(theme_.dialogButtonMarginX, dpi_, 96);
    const int buttonMarginY = MulDiv(theme_.dialogButtonMarginY, dpi_, 96);
    int buttonHeight = 0;
    for (size_t buttonIndex = 0; buttonIndex < buttons_.size(); ++buttonIndex) {
        TEXTMETRICW metrics{};
        HGDIOBJ old = SelectObject(dc, buttonFont);
        GetTextMetricsW(dc, &metrics);
        SelectObject(dc, old);
        buttonHeight = std::max<int>(buttonHeight, static_cast<int>(metrics.tmHeight) +
                                                       buttonPadY * 2);
    }
    buttonHeight = std::max(buttonHeight, MulDiv(22, dpi_, 96));

    height_ = pad + contentHeight + choiceBlockHeight +
              MulDiv(theme_.dialogFooterMarginTop, dpi_, 96) +
              MulDiv(theme_.dialogButtonRowTop, dpi_, 96) + buttonHeight + buttonMarginY * 2 +
              MulDiv(theme_.dialogButtonRowBottom, dpi_, 96) + pad;

    iconRect_ = RECT{pad + rowPad, pad, pad + rowPad + iconSize, pad + iconSize};
    messageRect_ = RECT{textLeft, pad, width_ - pad, pad + messageHeight};
    detailRect_ = RECT{textLeft, messageRect_.bottom + detailGap, width_ - pad,
                       messageRect_.bottom + detailGap + detailTextHeight};
    choiceRects_.assign(choices_.size(), RECT{});
    int choiceTop = pad + contentHeight + MulDiv(theme_.dialogMessageGap, dpi_, 96);
    for (size_t i = 0; i < choices_.size(); ++i) {
        choiceRects_[i] = RECT{textLeft, choiceTop, width_ - pad, choiceTop + choiceRowHeight};
        choiceTop += choiceRowHeight;
    }

    // Buttons are right-aligned inside the row's 10 px padding
    // (.dialog-buttons-row { padding: 20px 10px 10px }). The rows are right-aligned,
    // so CSS's `.dialog-buttons { margin-left: 67px }` cannot move them: it only
    // bounds how far left they can run, and a GDI row that never wraps has no use
    // for that bound — the token that carried it was removed rather than faked.
    const int rowRight = width_ - pad - MulDiv(theme_.dialogButtonRowX, dpi_, 96);
    int x = rowRight;
    const int buttonTop = pad + contentHeight + choiceBlockHeight +
                          MulDiv(theme_.dialogFooterMarginTop, dpi_, 96) +
                          MulDiv(theme_.dialogButtonRowTop, dpi_, 96) + buttonMarginY;
    for (int i = static_cast<int>(buttons_.size()) - 1; i >= 0; --i) {
        const int w = measureWidth(dc, buttonFont, buttons_[static_cast<size_t>(i)].label) +
                      buttonPadX * 2;
        x -= w;
        buttonRects_[static_cast<size_t>(i)] =
            RECT{x, buttonTop, x + w, buttonTop + buttonHeight};
        x -= buttonMarginX;
    }
    ReleaseDC(box_, dc);
}

void VcDialog::paint(HDC dc) {
    RECT client{0, 0, width_, height_};
    HDC mem = CreateCompatibleDC(dc);
    // 32 bpp DIB so the ink diagnostic can read the pixels back.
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

    HBRUSH background = CreateSolidBrush(toColor(theme_.dialogBackground));
    FillRect(mem, &client, background);
    DeleteObject(background);
    SetBkMode(mem, TRANSPARENT);

    if (icon_ != DialogIcon::None) {
        unsigned codepoint = 0xEA74;  // codicon info
        Rgba colour = theme_.editorInfoForeground;
        if (icon_ == DialogIcon::Error) {
            codepoint = 0xEA87;
            colour = theme_.editorErrorForeground;
        } else if (icon_ == DialogIcon::Warning) {
            codepoint = 0xEA6C;
            colour = theme_.editorWarningForeground;
        }
        drawCodiconGlyph(mem, assetDir_, codepoint, theme_.dialogIconSize, dpi_, colour, iconRect_);
    }

    HGDIOBJ oldFont = SelectObject(mem, dlgFont(theme_.dialogMessageFontSize, dpi_));
    SetTextColor(mem, toColor(theme_.dialogForeground));
    RECT message = messageRect_;
    DrawTextW(mem, message_.c_str(), -1, &message,
              DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    if (!detail_.empty()) {
        SelectObject(mem, dlgFont(theme_.dialogDetailFontSize, dpi_));
        SetTextColor(mem, toColor(blend(theme_.descriptionForeground, theme_.dialogBackground)));
        RECT detail = detailRect_;
        DrawTextW(mem, detail_.c_str(), -1, &detail,
                  DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    }

    // Choice rows: a 16 px checkbox, the label, then the description dimmed.
    // `buttonBackground` marks a checked box; the row highlight is VS Code's
    // list.hoverBackground so a focused row reads the same as a hovered list row.
    const int choiceCheck = MulDiv(16, dpi_, 96);
    for (size_t i = 0; i < choices_.size(); ++i) {
        const DialogChoice &choice = choices_[i];
        const RECT &rect = choiceRects_[i];
        if (static_cast<int>(i) == focusedChoice_) {
            RECT row = rect;
            row.left -= MulDiv(6, dpi_, 96);
            row.right += MulDiv(6, dpi_, 96);
            fillRound(mem, row, toColor(theme_.listHoverBackground), MulDiv(3, dpi_, 96));
        }
        RECT box{rect.left, rect.top + (rect.bottom - rect.top - choiceCheck) / 2,
                 rect.left + choiceCheck, rect.top + (rect.bottom - rect.top + choiceCheck) / 2};
        fillRound(mem, box, toColor(choice.checked ? theme_.buttonBackground
                                                   : theme_.inputBackground),
                  MulDiv(3, dpi_, 96));
        const Rgba uncheckedBorder =
            theme_.inputBorder.a > 0 ? theme_.inputBorder : theme_.widgetBorder;
        frameRound(mem, box, toColor(choice.checked ? theme_.buttonBackground : uncheckedBorder),
                   MulDiv(3, dpi_, 96));
        if (choice.checked) {
            drawCodiconGlyph(mem, assetDir_, 0xEAB2 /* codicon check */,
                             MulDiv(12, dpi_, 96), dpi_, theme_.buttonForeground, box);
        }
        SelectObject(mem, dlgFont(theme_.dialogMessageFontSize, dpi_));
        SetTextColor(mem, toColor(theme_.dialogForeground));
        RECT label{box.right + MulDiv(8, dpi_, 96), rect.top, rect.right, rect.bottom};
        if (!choice.description.empty()) {
            const int labelWidth = measureWidth(mem, dlgFont(theme_.dialogMessageFontSize, dpi_),
                                                choice.label) +
                                   MulDiv(12, dpi_, 96);
            label.right = std::min(label.right, label.left + labelWidth);
        }
        DrawTextW(mem, choice.label.c_str(), -1, &label,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (!choice.description.empty()) {
            SelectObject(mem, dlgFont(theme_.dialogDetailFontSize, dpi_));
            SetTextColor(mem, toColor(blend(theme_.descriptionForeground, theme_.dialogBackground)));
            RECT description{label.right, rect.top, rect.right, rect.bottom};
            DrawTextW(mem, choice.description.c_str(), -1, &description,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
    }

    SelectObject(mem, dlgFont(theme_.dialogButtonFontSize, dpi_));
    for (size_t i = 0; i < buttons_.size(); ++i) {
        const DialogButton &button = buttons_[i];
        const RECT &rect = buttonRects_[i];
        const bool hovered = static_cast<int>(i) == hover_;
        const bool pressed = static_cast<int>(i) == pressed_;
        Rgba fill = button.primary ? theme_.buttonBackground : theme_.buttonSecondaryBackground;
        if (pressed) {
            fill = button.primary ? theme_.buttonHoverBackground
                                  : theme_.buttonSecondaryHoverBackground;
        } else if (hovered) {
            fill = button.primary ? theme_.buttonHoverBackground
                                  : theme_.buttonSecondaryHoverBackground;
        }
        fillRound(mem, rect, toColor(fill), MulDiv(2, dpi_, 96));
        if (button.id == defaultId_) {
            RECT focus = rect;
            InflateRect(&focus, 1, 1);
            frameRect(mem, focus, toColor(theme_.focusBorder));
        }
        SetTextColor(mem, toColor(button.primary ? theme_.buttonForeground
                                                 : theme_.buttonSecondaryForeground));
        RECT text = rect;
        DrawTextW(mem, button.label.c_str(), -1, &text,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SelectObject(mem, oldFont);
    frameRound(mem, client, toColor(theme_.dialogBorder), MulDiv(theme_.dialogRadius, dpi_, 96));

    // Diagnostics: count pixels that are not the flat dialog background.
    inkPixels_ = 0;
    const uint32_t backgroundPixel = dibPixel(toColor(theme_.dialogBackground));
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

int VcDialog::buttonAt(POINT point) const {
    for (size_t i = 0; i < buttonRects_.size(); ++i) {
        if (PtInRect(&buttonRects_[i], point)) return static_cast<int>(i);
    }
    return -1;
}

int VcDialog::choiceAt(POINT point) const {
    for (size_t i = 0; i < choiceRects_.size(); ++i) {
        if (PtInRect(&choiceRects_[i], point)) return static_cast<int>(i);
    }
    return -1;
}

// A single-select list accepts on click (VS Code's quick pick does the same); a
// multi-select list only flips the box and waits for the primary button.
void VcDialog::toggleChoice(int index) {
    if (index < 0 || index >= static_cast<int>(choices_.size())) return;
    DialogChoice &choice = choices_[static_cast<size_t>(index)];
    if (multiSelect_) {
        choice.checked = !choice.checked;
        focusedChoice_ = index;
        InvalidateRect(box_, nullptr, FALSE);
        return;
    }
    for (DialogChoice &other : choices_) other.checked = false;
    choice.checked = true;
    finish(1000 + index);
}

void VcDialog::finish(int id) {
    if (done_) return;
    result_ = id;
    done_ = true;
    if (box_) ShowWindow(box_, SW_HIDE);
    if (scrim_) ShowWindow(scrim_, SW_HIDE);
}

LRESULT CALLBACK VcDialog::scrimProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto *self = reinterpret_cast<VcDialog *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        self = reinterpret_cast<VcDialog *>(
            reinterpret_cast<CREATESTRUCTW *>(lParam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return TRUE;
    }
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg == WM_LBUTTONDOWN) {
        if (self->box_) {
            SetForegroundWindow(self->box_);
            SetFocus(self->box_);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK VcDialog::windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto *self = reinterpret_cast<VcDialog *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        self = reinterpret_cast<VcDialog *>(
            reinterpret_cast<CREATESTRUCTW *>(lParam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->box_ = hwnd;
        return TRUE;
    }
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    return self->handle(msg, wParam, lParam);
}

LRESULT VcDialog::handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(box_, &ps);
            paint(dc);
            EndPaint(box_, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const int hover = buttonAt(point);
            const int choiceHover = choiceAt(point);
            const bool clickable = hover >= 0 || choiceHover >= 0;
            if (hover != hover_ || (choiceHover >= 0 && choiceHover != focusedChoice_)) {
                hover_ = hover;
                if (choiceHover >= 0) focusedChoice_ = choiceHover;
                InvalidateRect(box_, nullptr, FALSE);
            }
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, box_, 0};
            TrackMouseEvent(&track);
            SetCursor(LoadCursorW(nullptr, clickable ? IDC_HAND : IDC_ARROW));
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                POINT point{};
                GetCursorPos(&point);
                ScreenToClient(box_, &point);
                SetCursor(LoadCursorW(nullptr, (buttonAt(point) >= 0 || choiceAt(point) >= 0)
                                                  ? IDC_HAND
                                                  : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_MOUSELEAVE:
            if (hover_ != -1) {
                hover_ = -1;
                InvalidateRect(box_, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const int choice = choiceAt(point);
            if (choice >= 0) {
                pressed_ = -1;
                SetFocus(box_);
                toggleChoice(choice);
                return 0;
            }
            pressed_ = buttonAt(point);
            if (pressed_ >= 0) SetCapture(box_);
            InvalidateRect(box_, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const int pressed = pressed_;
            pressed_ = -1;
            if (GetCapture() == box_) ReleaseCapture();
            if (pressed >= 0 && buttonAt(point) == pressed) {
                finish(buttons_[static_cast<size_t>(pressed)].id);
            }
            InvalidateRect(box_, nullptr, FALSE);
            return 0;
        }
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                finish(cancelId_);
                return 0;
            }
            if (wParam == VK_RETURN) {
                finish(defaultId_);
                return 0;
            }
            if (!choices_.empty() && (wParam == VK_UP || wParam == VK_DOWN)) {
                const int count = static_cast<int>(choices_.size());
                focusedChoice_ = (focusedChoice_ + (wParam == VK_UP ? count - 1 : 1)) % count;
                InvalidateRect(box_, nullptr, FALSE);
                return 0;
            }
            if (!choices_.empty() && (wParam == VK_SPACE || wParam == VK_LEFT ||
                                       wParam == VK_RIGHT)) {
                toggleChoice(focusedChoice_);
                return 0;
            }
            break;
        case WM_TIMER:
            if (wParam == 1) {
                KillTimer(box_, 1);
                finish(cancelId_);
                return 0;
            }
            break;
        case WM_CLOSE:
            finish(cancelId_);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(box_, msg, wParam, lParam);
}

}  // namespace nc
