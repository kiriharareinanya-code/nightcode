#include "quickpick.hpp"

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <cstring>
#include <iterator>

#include "anim.hpp"
#include "i18n.hpp"
#include "icons.hpp"

namespace nc {
namespace {

constexpr wchar_t kClassName[] = L"NC_CommandPalette";

// VS Code quick input metrics (quickInputController.MAX_WIDTH / updateLayout,
// quickInput.css .quick-input-widget and .quick-input-list). The width, top offset,
// header padding, input box height and visible-row cap live in themes/tokens.json
// (quickInput*), so those are read through `theme_`; the rest are the CSS values
// that have no token.
constexpr int kWidthGoldenCut = 62;     // updateLayout(): width = min(w * 0.62, 600)
constexpr int kRowHeightDip = 22;       // .quick-input-list line-height: 22px
constexpr int kHeaderPadBottomDip = 2;
constexpr int kRowInsetDip = 6;         // .quick-input-list .monaco-scrollable-element padding 0 6px
constexpr int kInputListPadDip = 6;     // .quick-input-list-entry { padding: 0 6px }
constexpr int kListPadBottomDip = 5;    // .quick-input-list .monaco-list padding-bottom: 5px
constexpr int kRadiusDip = 6;           // .quick-input-widget border-radius: 6px
constexpr int kRowRadiusDip = 3;        // .quick-input-list .monaco-list-row border-radius: 3px

COLORREF toColor(const Rgba &c) { return RGB(c.r, c.g, c.b); }

}  // namespace

CommandPalette::~CommandPalette() {
    destroyFonts();
    if (editBrush_) DeleteObject(editBrush_);
    if (memDC_) {
        if (memOld_) SelectObject(memDC_, memOld_);
        DeleteDC(memDC_);
    }
    if (memBitmap_) DeleteObject(memBitmap_);
    if (window_) DestroyWindow(window_);
}

int CommandPalette::px(int logical) const { return MulDiv(logical, dpi_ > 0 ? dpi_ : 96, 96); }

void CommandPalette::destroyFonts() {
    if (uiFont_) DeleteObject(uiFont_);
    if (smallFont_) DeleteObject(smallFont_);
    uiFont_ = nullptr;
    smallFont_ = nullptr;
}

void CommandPalette::ensureFonts() {
    destroyFonts();
    const wchar_t *family = uiFontFamily();
    uiFont_ = CreateFontW(-px(theme_.uiFontSizePx), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, family);
    smallFont_ = CreateFontW(-px(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, family);
}

bool CommandPalette::create(HWND owner, const Theme &theme) {
    if (window_) return true;
    owner_ = owner;
    theme_ = theme;
    dpi_ = owner ? static_cast<int>(GetDpiForWindow(owner)) : 96;
    if (dpi_ <= 0) dpi_ = 96;
    ensureFonts();

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = &CommandPalette::proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);
        registered = true;
    }

    window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW, kClassName, L"", WS_POPUP | WS_CLIPSIBLINGS,
                              0, 0, 0, 0, owner, nullptr, GetModuleHandleW(nullptr), this);
    if (!window_) return false;

    edit_ = CreateWindowExW(0, L"EDIT", L"",
                            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 0, 0,
                            window_, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (edit_) {
        SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);
        SendMessageW(edit_, EM_SETLIMITTEXT, 256, 0);
        SetWindowLongPtrW(edit_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        oldEditProc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            edit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&CommandPalette::editProc)));
    }
    ShowWindow(window_, SW_HIDE);
    return true;
}

void CommandPalette::setTheme(const Theme &theme) {
    theme_ = theme;
    ensureFonts();
    if (edit_) {
        SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);
        InvalidateRect(edit_, nullptr, TRUE);
    }
    if (editBrush_) {
        DeleteObject(editBrush_);
        editBrush_ = nullptr;
    }
    if (window_) InvalidateRect(window_, nullptr, TRUE);
}

void CommandPalette::setItems(std::vector<PaletteItem> items) {
    inputHandler_ = {};
    model_.setItems(std::move(items));
    if (window_) {
        relayout();
        InvalidateRect(window_, nullptr, FALSE);
    }
}

std::vector<std::wstring> CommandPalette::resultLabels() const {
    std::vector<std::wstring> labels;
    labels.reserve(model_.results().size());
    for (const PaletteItem *item : model_.results()) {
        labels.push_back(item->text.empty() ? std::wstring(T(item->label)) : item->text);
    }
    return labels;
}

void CommandPalette::setInputHandler(std::function<void(std::wstring)> handler) {
    model_.setItems({});
    inputHandler_ = std::move(handler);
}

void CommandPalette::setAcceptHandler(std::function<void(int)> handler) {
    acceptHandler_ = std::move(handler);
}

void CommandPalette::setCloseHandler(std::function<void()> handler) {
    closeHandler_ = std::move(handler);
}

bool CommandPalette::visible() const { return window_ && IsWindowVisible(window_); }

void CommandPalette::show() {
    if (!window_) return;
    model_.setQuery(L"");
    scroll_ = 0;
    if (edit_) SetWindowTextW(edit_, L"");
    relayout();
    SetWindowPos(window_, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    nc::preparePopupFade(window_, 40);
    ShowWindow(window_, SW_SHOW);
    SetForegroundWindow(window_);
    if (edit_) {
        SetFocus(edit_);
        SendMessageW(edit_, EM_SETSEL, 0, -1);
    }
    InvalidateRect(window_, nullptr, TRUE);
    // Same reason as the find widget: a freshly shown child overlay needs its
    // first paint synchronously or the shell's next frame can leave it blank.
    RedrawWindow(window_, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    nc::startPopupFade(window_, 110, 0, 255);
}

void CommandPalette::hide() {
    if (!window_) return;
    nc::stopPopupFade(window_);
    ShowWindow(window_, SW_HIDE);
    if (inputHandler_ && edit_) SetWindowTextW(edit_, L"");
    inputHandler_ = {};
    if (owner_) SetForegroundWindow(owner_);
}

void CommandPalette::cycle(int delta) {
    if (!visible()) return;
    model_.moveSelection(delta);
    ensureSelectionVisible();
    InvalidateRect(window_, nullptr, FALSE);
}

void CommandPalette::setQuery(const std::wstring &query) {
    if (!edit_) return;
    SetWindowTextW(edit_, query.c_str());
    SendMessageW(edit_, EM_SETSEL, 0, -1);
}

void CommandPalette::setPrefix(const std::wstring &prefix) {
    prefix_ = prefix;
    if (window_) {
        relayout();
        InvalidateRect(window_, nullptr, FALSE);
    }
}

void CommandPalette::setPlaceholder(const std::wstring &placeholder) {
    placeholder_ = placeholder;
    if (edit_) {
        SendMessageW(edit_, EM_SETCUEBANNER, TRUE,
                     reinterpret_cast<LPARAM>(placeholder_.c_str()));
    }
}

void CommandPalette::reposition(const RECT &containerRect) {
    if (!window_ || !owner_) return;
    // The caller passes the workbench client rectangle (the quick input's
    // positioning container, `layoutService.activeContainer`); this is a popup,
    // so everything ends up in screen coordinates.
    containerRect_ = containerRect;
    relayout();
    InvalidateRect(window_, nullptr, FALSE);
}

int CommandPalette::visibleRows() const {
    if (inputHandler_) return 0;
    const int count = static_cast<int>(model_.results().size());
    // quickInputController.updateLayout(): the list is laid out at 40 % of the
    // container height, and quickInput.css caps it at 20 rows of 22 px.
    const int containerHeight = static_cast<int>(containerRect_.bottom - containerRect_.top);
    const int heightRows = std::max(1, (containerHeight * 40 / 100) / std::max(1, px(kRowHeightDip)));
    return std::max(1, std::min(std::min(theme_.quickInputMaxVisibleRows, heightRows), count));
}

void CommandPalette::relayout() {
    if (!window_) return;
    const int containerWidth = static_cast<int>(containerRect_.right - containerRect_.left);
    // updateLayout(): width = min(container width * 0.62, MAX_WIDTH 600).
    const int width =
        std::max(px(320), std::min(px(theme_.quickInputWidth), containerWidth * kWidthGoldenCut / 100));
    // .quick-input-header padding 6px 6px 2px, a 24 px input box, the 22 px rows
    // and .quick-input-list padding-bottom 5px, inside the 1 px widget border.
    const int height = 2 * px(1) + px(theme_.quickInputPadding) +
                       px(theme_.quickInputInputHeight) +
                       px(kHeaderPadBottomDip) + visibleRows() * px(kRowHeightDip) +
                       px(kListPadBottomDip);
    POINT origin{containerRect_.left, containerRect_.top};
    ClientToScreen(owner_, &origin);
    const int left = origin.x + (containerWidth - width) / 2;
    // computeContainerOffset(): with the command centre visible the quick input
    // starts 6 px below the top of the workbench — it overlaps the title bar, so
    // it reads as the search box growing into the palette instead of a new frame
    // appearing underneath the chrome.
    const int top = origin.y + px(theme_.quickInputTop);
    SetWindowPos(window_, HWND_TOP, left, top, width, height, SWP_NOACTIVATE);

    // Keep the selection inside the visible window.
    ensureSelectionVisible();

    if (edit_) {
        // .quick-input-header padding 6px + the input box's own 6 px text padding,
        // offset by the 1 px widget border.
        const int inputLeft =
            px(1) + px(theme_.quickInputPadding) + (prefix_.empty() ? px(6) : px(20));
        const int inputTop = px(1) + px(theme_.quickInputPadding);
        SetWindowPos(edit_, nullptr, inputLeft, inputTop + px(3),
                     std::max(1, width - inputLeft - px(1) - px(theme_.quickInputPadding) - px(4)),
                     std::max(1, px(theme_.quickInputInputHeight) - px(6)),
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }

    // .quick-input-widget border-radius: 6px.
    HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, px(kRadiusDip * 2),
                                     px(kRadiusDip * 2));
    SetWindowRgn(window_, region, TRUE);  // the window owns the region now
}

void CommandPalette::ensureSelectionVisible() {
    const int count = static_cast<int>(model_.results().size());
    if (count == 0) {
        scroll_ = 0;
        return;
    }
    const int rows = std::max(1, visibleRows());
    if (model_.selection() < scroll_) scroll_ = model_.selection();
    if (model_.selection() >= scroll_ + rows) scroll_ = model_.selection() - rows + 1;
    scroll_ = std::max(0, std::min(scroll_, std::max(0, count - 1)));
}

void CommandPalette::accept() {
    if (inputHandler_) {
        // Move it before hide(): the handler may immediately open another step.
        auto submit = std::move(inputHandler_);
        std::wstring text(static_cast<size_t>(GetWindowTextLengthW(edit_)) + 1, L'\0');
        text.resize(GetWindowTextW(edit_, text.data(), static_cast<int>(text.size())));
        SetWindowTextW(edit_, L"");
        hide();
        submit(std::move(text));
        return;
    }
    const PaletteItem *item = model_.selected();
    const int command = item ? item->command : 0;
    hide();
    if (command != 0 && acceptHandler_) acceptHandler_(command);
}

// ---------------------------------------------------------------- painting

void CommandPalette::paint(HDC dc) {
    RECT client{};
    GetClientRect(window_, &client);
    const int width = client.right;
    const int height = client.bottom;
    if (width <= 0 || height <= 0) return;

    HDC target = dc;
    if (!memDC_ || memWidth_ != width || memHeight_ != height) {
        if (memDC_) {
            if (memOld_) SelectObject(memDC_, memOld_);
            DeleteDC(memDC_);
            memDC_ = nullptr;
        }
        if (memBitmap_) {
            DeleteObject(memBitmap_);
            memBitmap_ = nullptr;
        }
        memDC_ = CreateCompatibleDC(dc);
        if (memDC_) {
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            info.bmiHeader.biWidth = width;
            info.bmiHeader.biHeight = -height;
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            void *bits = nullptr;
            memBitmap_ = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (memBitmap_) {
                memOld_ = SelectObject(memDC_, memBitmap_);
                memWidth_ = width;
                memHeight_ = height;
                target = memDC_;
            }
        }
    } else {
        target = memDC_;
    }

    HBRUSH background = CreateSolidBrush(toColor(theme_.widgetBackground));
    FillRect(target, &client, background);
    DeleteObject(background);

    // .quick-input-header { padding: 6px 6px 2px 6px } around a 24 px input box.
    const int headerTop = px(1) + px(theme_.quickInputPadding);
    const int inputHeight = px(theme_.quickInputInputHeight);
    RECT input{px(1) + px(theme_.quickInputPadding), headerTop,
               width - px(1) - px(theme_.quickInputPadding),
               headerTop + inputHeight};
    HBRUSH inputBrush = CreateSolidBrush(toColor(theme_.inputBackground));
    FillRect(target, &input, inputBrush);
    DeleteObject(inputBrush);
    if (theme_.inputBorder.a > 0) {
        HBRUSH inputBorderBrush = CreateSolidBrush(toColor(theme_.inputBorder));
        FrameRect(target, &input, inputBorderBrush);
        DeleteObject(inputBorderBrush);
    }

    HPEN borderPen = CreatePen(PS_SOLID, 1, toColor(theme_.widgetBorder));
    HGDIOBJ oldPen = SelectObject(target, borderPen);
    HGDIOBJ oldBrush = SelectObject(target, GetStockObject(NULL_BRUSH));
    RoundRect(target, 0, 0, width, height, px(kRadiusDip * 2), px(kRadiusDip * 2));
    SelectObject(target, oldBrush);
    SelectObject(target, oldPen);
    DeleteObject(borderPen);

    SetBkMode(target, TRANSPARENT);
    HGDIOBJ oldFont = SelectObject(target, uiFont_);
    SetTextColor(target, toColor(theme_.descriptionForeground));
    if (!prefix_.empty()) {
        RECT prefix{px(1) + px(theme_.quickInputPadding) + px(6), headerTop,
                    px(1) + px(theme_.quickInputPadding) + px(18),
                    headerTop + inputHeight};
        DrawTextW(target, prefix_.c_str(), -1, &prefix,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    const auto &results = model_.results();
    const int rows = visibleRows();
    const int rowHeight = px(kRowHeightDip);
    // After the header (input + its 2 px bottom padding).
    const int listTop = headerTop + inputHeight + px(kHeaderPadBottomDip);

    if (results.empty() && !inputHandler_) {
        RECT row{px(1) + px(kRowInsetDip) + px(kInputListPadDip), listTop,
                 width - px(1) - px(kRowInsetDip), listTop + rowHeight};
        SetTextColor(target, toColor(theme_.descriptionForeground));
        DrawTextW(target, T(Str::NoMatchingCommands), -1, &row,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else {
        const int first = std::min(scroll_, std::max(0, static_cast<int>(results.size()) - 1));
        const int rowLeft = px(1) + px(kRowInsetDip);
        const int rowRight = width - px(1) - px(kRowInsetDip);
        for (int i = 0; i < rows; ++i) {
            const int index = first + i;
            if (index >= static_cast<int>(results.size())) break;
            const PaletteItem &item = *results[static_cast<size_t>(index)];
            RECT row{rowLeft, listTop + i * rowHeight, rowRight,
                     listTop + (i + 1) * rowHeight};
            const bool selected = index == model_.selection();
            if (selected) {
                HBRUSH brush = CreateSolidBrush(toColor(theme_.listActiveSelectionBackground));
                HGDIOBJ old = SelectObject(target, brush);
                HGDIOBJ pen = SelectObject(target, GetStockObject(NULL_PEN));
                RoundRect(target, row.left, row.top, row.right, row.bottom,
                          px(kRowRadiusDip * 2), px(kRowRadiusDip * 2));
                SelectObject(target, pen);
                SelectObject(target, old);
                DeleteObject(brush);
            } else if (index == hover_) {
                HBRUSH brush = CreateSolidBrush(toColor(theme_.listHoverBackground));
                HGDIOBJ old = SelectObject(target, brush);
                HGDIOBJ pen = SelectObject(target, GetStockObject(NULL_PEN));
                RoundRect(target, row.left, row.top, row.right, row.bottom,
                          px(kRowRadiusDip * 2), px(kRowRadiusDip * 2));
                SelectObject(target, pen);
                SelectObject(target, old);
                DeleteObject(brush);
            }

            const COLORREF foreground =
                toColor(selected ? theme_.listActiveSelectionForeground : theme_.editorForeground);
            SetTextColor(target, foreground);
            const bool hasShortcut = item.shortcut && item.shortcut[0];
            int shortcutReserve = 0;
            if (hasShortcut) {
                SIZE shortcutSize{};
                GetTextExtentPoint32W(target, item.shortcut, static_cast<int>(wcslen(item.shortcut)),
                                      &shortcutSize);
                shortcutReserve = shortcutSize.cx + px(16);
            }
            // .quick-input-list .quick-input-list-entry { padding: 0 6px }
            RECT label{row.left + px(kInputListPadDip), row.top,
                       row.right - px(kInputListPadDip) - shortcutReserve, row.bottom};
            if (!item.icon.empty()) {
                // Asset icon (e.g. VS Code's eye / check buttons on a quick pick
                // entry), then the label starts after it.
                RECT glyph{row.left + px(kInputListPadDip), row.top + (rowHeight - px(16)) / 2,
                           row.left + px(kInputListPadDip) + px(16),
                           row.top + (rowHeight + px(16)) / 2};
                drawAssetIcon(target, assetDir_, item.icon.c_str(),
                              selected ? "active" : "normal", glyph, 16, dpi_);
                label.left += px(16) + px(6);
            }
            DrawTextW(target, item.text.empty() ? T(item.label) : item.text.c_str(), -1, &label,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

            if (hasShortcut) {
                SetTextColor(target, toColor(selected ? theme_.listActiveSelectionForeground
                                                      : theme_.descriptionForeground));
                RECT shortcut{row.left, row.top, row.right - px(kInputListPadDip), row.bottom};
                DrawTextW(target, item.shortcut, -1, &shortcut,
                          DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
        }
    }
    SelectObject(target, oldFont);

    if (target != dc) BitBlt(dc, 0, 0, width, height, target, 0, 0, SRCCOPY);
}

// ---------------------------------------------------------------- messages

int CommandPalette::rowAt(int y) const {
    const int listTop = px(1) + px(theme_.quickInputPadding) +
                        px(theme_.quickInputInputHeight) + px(kHeaderPadBottomDip);
    if (y < listTop) return -1;
    const int index = (y - listTop) / std::max(1, px(kRowHeightDip));
    if (index < 0 || index >= visibleRows()) return -1;
    const int absolute = scroll_ + index;
    if (absolute >= static_cast<int>(model_.results().size())) return -1;
    return absolute;
}

LRESULT CALLBACK CommandPalette::proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto *self = reinterpret_cast<CommandPalette *>(
            reinterpret_cast<CREATESTRUCTW *>(lParam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->window_ = hwnd;
        return TRUE;
    }
    auto *self = reinterpret_cast<CommandPalette *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    return self->handle(msg, wParam, lParam);
}

LRESULT CALLBACK CommandPalette::editProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto *self = reinterpret_cast<CommandPalette *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg == WM_KEYDOWN) {
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        switch (wParam) {
            case VK_DOWN:
                self->model_.moveSelection(1);
                self->ensureSelectionVisible();
                InvalidateRect(self->window_, nullptr, FALSE);
                return 0;
            case VK_UP:
                self->model_.moveSelection(-1);
                self->ensureSelectionVisible();
                InvalidateRect(self->window_, nullptr, FALSE);
                return 0;
            case VK_NEXT:
                self->model_.moveSelection(self->theme_.quickInputMaxVisibleRows);
                self->ensureSelectionVisible();
                InvalidateRect(self->window_, nullptr, FALSE);
                return 0;
            case VK_PRIOR:
                self->model_.moveSelection(-self->theme_.quickInputMaxVisibleRows);
                self->ensureSelectionVisible();
                InvalidateRect(self->window_, nullptr, FALSE);
                return 0;
            case VK_RETURN:
                self->accept();
                return 0;
            case VK_ESCAPE:
                self->hide();
                if (self->closeHandler_) self->closeHandler_();
                return 0;
            case VK_F1:
                return 0;
            default:
                (void)shift;
                break;
        }
    }
    return CallWindowProcW(self->oldEditProc_ ? self->oldEditProc_ : DefWindowProcW, hwnd, msg,
                           wParam, lParam);
}

LRESULT CommandPalette::handle(UINT msg, WPARAM wParam, LPARAM lParam) {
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
        case WM_SIZE:
            relayout();
            InvalidateRect(window_, nullptr, FALSE);
            return 0;
        case WM_MOUSEMOVE: {
            const int y = GET_Y_LPARAM(lParam);
            const int row = rowAt(y);
            if (row != hover_) {
                hover_ = row;
                InvalidateRect(window_, nullptr, FALSE);
            }
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window_, 0};
            TrackMouseEvent(&track);
            return 0;
        }
        case WM_MOUSELEAVE:
            if (hover_ != -1) {
                hover_ = -1;
                InvalidateRect(window_, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            const int row = rowAt(GET_Y_LPARAM(lParam));
            if (row >= 0) {
                model_.setSelection(row);
                accept();
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (delta == 0) return 0;
            model_.moveSelection(delta > 0 ? -3 : 3);
            ensureSelectionVisible();
            InvalidateRect(window_, nullptr, FALSE);
            return 0;
        }
        case WM_COMMAND:
            if (reinterpret_cast<HWND>(lParam) == edit_ && HIWORD(wParam) == EN_CHANGE) {
                if (inputHandler_) return 0;
                wchar_t buffer[512]{};
                const int length = GetWindowTextW(edit_, buffer, static_cast<int>(std::size(buffer)));
                const std::wstring query(length > 0 ? std::wstring(buffer, static_cast<size_t>(length))
                                                    : std::wstring());
                model_.setQuery(query);
                if (queryChangedHandler_) queryChangedHandler_(query);
                scroll_ = 0;
                relayout();
                InvalidateRect(window_, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_CTLCOLOREDIT:
            if (reinterpret_cast<HWND>(lParam) == edit_) {
                HDC dc = reinterpret_cast<HDC>(wParam);
                SetTextColor(dc, toColor(theme_.inputForeground));
                SetBkColor(dc, toColor(theme_.inputBackground));
                if (!editBrush_) {
                    editBrush_ = CreateSolidBrush(toColor(theme_.inputBackground));
                }
                return reinterpret_cast<LRESULT>(editBrush_);
            }
            break;
        default:
            break;
    }
    return DefWindowProcW(window_, msg, wParam, lParam);
}

}  // namespace nc
