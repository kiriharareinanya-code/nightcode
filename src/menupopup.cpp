#include "menupopup.hpp"

#include <windowsx.h>

#include <algorithm>
#include <cwchar>
#include <vector>

#include "anim.hpp"
#include "i18n.hpp"

namespace nc {
namespace {

// VS Code 1.104 menu widget (menu.ts getMenuWidgetCSS + dark_plus dark_vs):
// 13 px font, 2em rows (26 px), 4 px vertical padding, 2em label/keybinding
// padding, 4 px row side margin with a 4 px radius, #252526 background,
// #454545 separator, menu.selection* for the highlighted row.
constexpr int kItemHeight = 26;
constexpr int kPadX = 26;
constexpr int kPadY = 4;
constexpr int kMinWidth = 160;
constexpr int kShortcutGap = 32;
constexpr int kSeparatorHeight = 11;
constexpr int kRowInset = 4;

struct State {
    const MenuItem *items = nullptr;
    int count = 0;
    int hover = -1;
    int chosen = 0;
    bool running = true;
    Theme theme;
    HFONT font = nullptr;
    int dpi = 96;
    int width = 0;
    int height = 0;
    bool leaveTracking = false;
    std::vector<int> itemTop;
    std::vector<int> itemHeight;
};

int S(const State &state, int value) { return MulDiv(value, state.dpi, 96); }

int textWidth(HDC dc, HFONT font, const wchar_t *text) {
    if (!text || !text[0]) return 0;
    HGDIOBJ old = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &size);
    SelectObject(dc, old);
    return size.cx;
}

void computeLayout(State &state, HDC dc) {
    int widest = S(state, kMinWidth);
    for (int k = 0; k < state.count; ++k) {
        const MenuItem &item = state.items[k];
        if (item.command == 0) continue;
        const int labelWidth = textWidth(dc, state.font, item.label);
        const int shortcutWidth = textWidth(dc, state.font, item.shortcut);
        const int total = S(state, kPadX) * 2 + labelWidth +
                          (shortcutWidth > 0 ? S(state, kShortcutGap) + shortcutWidth : 0);
        widest = std::max(widest, total);
    }
    state.width = widest;

    state.itemTop.assign(static_cast<size_t>(state.count), 0);
    state.itemHeight.assign(static_cast<size_t>(state.count), 0);

    int y = S(state, kPadY);
    for (int k = 0; k < state.count; ++k) {
        const int h = (state.items[k].command == 0) ? S(state, kSeparatorHeight)
                                                    : S(state, kItemHeight);
        state.itemTop[static_cast<size_t>(k)] = y;
        state.itemHeight[static_cast<size_t>(k)] = h;
        y += h;
    }
    state.height = y + S(state, kPadY);
}

// The popup holds mouse capture, so WM_MOUSEMOVE keeps arriving after the cursor
// has left the menu entirely: coordinates can be negative or past the right edge.
// Comparing only y highlighted a row for a cursor that was never over it, which
// read as "the row lights up just because of the y coordinate". Both axes are
// checked, and anything outside the client rectangle is not a row.
int hitTest(const State &state, POINT pt) {
    if (pt.x < 0 || pt.x >= state.width || pt.y < 0 || pt.y >= state.height) return -1;
    for (int k = 0; k < state.count; ++k) {
        const int top = state.itemTop[static_cast<size_t>(k)];
        const int bottom = top + state.itemHeight[static_cast<size_t>(k)];
        if (pt.y >= top && pt.y < bottom) return k;
    }
    return -1;
}

void moveSelection(State &state, HWND hwnd, int delta) {
    int index = state.hover;
    for (int step = 0; step < state.count; ++step) {
        index += delta;
        if (index < 0) index = state.count - 1;
        if (index >= state.count) index = 0;
        if (state.items[index].command != 0) break;
    }
    state.hover = index;
    InvalidateRect(hwnd, nullptr, FALSE);
}

void commit(State &state, HWND hwnd) {
    if (state.hover >= 0 && state.hover < state.count) {
        const int command = state.items[state.hover].command;
        if (command != 0) {
            state.chosen = command;
            state.running = false;
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
    }
}

void fillRounded(HDC dc, const RECT &rect, COLORREF colour, int radius) {
    HBRUSH brush = CreateSolidBrush(colour);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius * 2, radius * 2);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(brush);
}

void paint(State &state, HWND hwnd, HDC dc) {
    RECT client{};
    GetClientRect(hwnd, &client);

    // The menu font must be selected *before* any text is drawn. CreateFontW in
    // showMenuPopup only measures the labels; without this SelectObject every
    // DrawTextW fell through to the DC's default System font, which is what made
    // the whole menu render in the Win3.x bitmap face.
    HGDIOBJ previousFont = nullptr;
    if (state.font) previousFont = SelectObject(dc, state.font);

    HBRUSH background = CreateSolidBrush(RGB(state.theme.widgetBackground.r,
                                             state.theme.widgetBackground.g,
                                             state.theme.widgetBackground.b));
    FillRect(dc, &client, background);
    DeleteObject(background);

    HPEN border = CreatePen(PS_SOLID, 1, RGB(state.theme.widgetBorder.r,
                                             state.theme.widgetBorder.g,
                                             state.theme.widgetBorder.b));
    HGDIOBJ oldPen = SelectObject(dc, border);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    // A square frame clipped by the rounded window region leaves chamfered
    // corners that read as an octagon; stroke the rounded outline instead.
    RoundRect(dc, 0, 0, client.right, client.bottom, S(state, 10), S(state, 10));
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(border);

    SetBkMode(dc, TRANSPARENT);

    for (int k = 0; k < state.count; ++k) {
        const MenuItem &item = state.items[k];
        const int top = state.itemTop[static_cast<size_t>(k)];
        const int height = state.itemHeight[static_cast<size_t>(k)];

        if (item.command == 0) {
            HPEN separator = CreatePen(PS_SOLID, 1, RGB(state.theme.menuSeparatorBackground.r,
                                                        state.theme.menuSeparatorBackground.g,
                                                        state.theme.menuSeparatorBackground.b));
            HGDIOBJ previous = SelectObject(dc, separator);
            const int y = top + height / 2;
            MoveToEx(dc, 0, y, nullptr);
            LineTo(dc, client.right, y);
            SelectObject(dc, previous);
            DeleteObject(separator);
            continue;
        }

        const bool selected = k == state.hover;
        RECT row{S(state, kRowInset), top, client.right - S(state, kRowInset), top + height};
        if (selected) {
            fillRounded(dc, row,
                        RGB(state.theme.menuSelectionBackground.r,
                            state.theme.menuSelectionBackground.g,
                            state.theme.menuSelectionBackground.b),
                        S(state, 4));
        }

        const Rgba fg = selected ? state.theme.menuSelectionForeground
                                 : state.theme.foreground;
        SetTextColor(dc, RGB(fg.r, fg.g, fg.b));

        RECT label{row.left + S(state, kPadX), top,
                   row.right - S(state, kPadX), top + height};
        DrawTextW(dc, item.label, -1, &label, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        if (item.shortcut && item.shortcut[0]) {
            const Rgba dim = selected ? state.theme.menuSelectionForeground
                                      : state.theme.descriptionForeground;
            SetTextColor(dc, RGB(dim.r, dim.g, dim.b));
            RECT shortcut{row.left, top, row.right - S(state, kPadX), top + height};
            DrawTextW(dc, item.shortcut, -1, &shortcut,
                      DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
    }

    if (previousFont) SelectObject(dc, previousFont);
}

LRESULT CALLBACK popupProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto *state = reinterpret_cast<State *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_NCCREATE:
            return TRUE;
        case WM_PAINT: {
            if (!state) return 0;
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            paint(*state, hwnd, dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!state) return 0;
            const POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const int index = hitTest(*state, pt);
            if (index != state->hover) {
                state->hover = index;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            // Leaving the menu must also drop the highlight, which the capture
            // prevents WM_MOUSELEAVE from doing on its own.
            if (index < 0 && state->leaveTracking) {
                state->leaveTracking = false;
            }
            if (!state->leaveTracking) {
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
                state->leaveTracking = TrackMouseEvent(&track) != 0;
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (!state) return 0;
            state->leaveTracking = false;
            if (state->hover != -1) {
                state->hover = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            if (!state) return 0;
            RECT client{};
            GetClientRect(hwnd, &client);
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (!PtInRect(&client, point)) {
                state->running = false;
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            state->hover = hitTest(*state, point);
            commit(*state, hwnd);
            return 0;
        }
        case WM_TOUCH: {
            // Menus are owned popups: without RegisterTouchWindow a finger arrives
            // only as promoted mouse input, and promotion is off for a window that
            // holds capture. Handling tap down (highlight) / tap up (commit) here
            // makes "tap a menu item" work on a touch screen.
            if (!state) return 0;
            const UINT count = LOWORD(wParam);
            std::vector<TOUCHINPUT> inputs(count);
            if (!GetTouchInputInfo(reinterpret_cast<HTOUCHINPUT>(lParam), count,
                                   inputs.data(), sizeof(TOUCHINPUT))) {
                return DefWindowProcW(hwnd, msg, wParam, lParam);
            }
            RECT client{};
            GetClientRect(hwnd, &client);
            POINT at{static_cast<int>(TOUCH_COORD_TO_PIXEL(inputs[0].x)),
                     static_cast<int>(TOUCH_COORD_TO_PIXEL(inputs[0].y))};
            ScreenToClient(hwnd, &at);
            const bool inside = PtInRect(&client, at) != 0;
            const bool up = (inputs[0].dwFlags & TOUCHEVENTF_UP) != 0;
            CloseTouchInputHandle(reinterpret_cast<HTOUCHINPUT>(lParam));

            if (!inside) {
                // A finger outside the menu dismisses it, like a click elsewhere.
                if (up) {
                    state->running = false;
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                }
                return 0;
            }
            const int index = hitTest(*state, at);
            if (index != state->hover) {
                state->hover = index;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (up) commit(*state, hwnd);
            return 0;
        }
        case WM_KEYDOWN: {
            if (!state) return 0;
            switch (wParam) {
                case VK_ESCAPE:
                    state->running = false;
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    return 0;
                case VK_RETURN:
                    commit(*state, hwnd);
                    return 0;
                case VK_UP:
                    moveSelection(*state, hwnd, -1);
                    return 0;
                case VK_DOWN:
                    moveSelection(*state, hwnd, 1);
                    return 0;
                default:
                    return 0;
            }
        }
        case WM_ACTIVATE:
            // A menu must not close just because activation failed (a background
            // process cannot always take the foreground). Outside clicks are
            // handled by the mouse capture in showMenuPopup instead.
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (state) state->running = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// The menu must use the same family and size as the rest of the chrome, or it
// falls back to the DC's bitmap System font (the Win3.x look). Shared by the
// popup and probeMenuPopup so the probe measures the font that is really used.
HFONT createMenuFont(const Theme &theme, int dpi) {
    const wchar_t *family = uiFontFamily();
    return CreateFontW(-MulDiv(theme.uiFontSizePx, dpi > 0 ? dpi : 96, 96), 0, 0, 0,
                       FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, family);
}

}  // namespace

int showMenuPopup(HWND owner, int x, int y, const MenuItem *items, int count,
                  const Theme &theme) {    if (!items || count <= 0) return 0;

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
        wc.lpfnWndProc = popupProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"NC_MenuPopup";
        RegisterClassExW(&wc);
        registered = true;
    }

    HDC screen = GetDC(nullptr);
    const int dpi = owner ? static_cast<int>(GetDpiForWindow(owner))
                          : GetDeviceCaps(screen, LOGPIXELSY);
    State state;
    state.items = items;
    state.count = count;
    state.theme = theme;
    state.dpi = dpi > 0 ? dpi : 96;
    state.font = createMenuFont(theme, state.dpi);
    computeLayout(state, screen);
    ReleaseDC(nullptr, screen);

    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (GetMonitorInfoW(MonitorFromPoint(POINT{x, y}, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const int right = static_cast<int>(monitor.rcWork.right);
        const int bottom = static_cast<int>(monitor.rcWork.bottom);
        const int left = static_cast<int>(monitor.rcWork.left);
        const int top = static_cast<int>(monitor.rcWork.top);
        if (x + state.width > right) x = right - state.width;
        if (y + state.height > bottom) y = std::max(top, y - state.height);
        x = std::max(x, left);
        y = std::max(y, top);
    }

    HWND hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"NC_MenuPopup", L"",
                                WS_POPUP, x, y, state.width, state.height, owner, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) {
        DeleteObject(state.font);
        return 0;
    }
    HRGN region = CreateRoundRectRgn(0, 0, state.width + 1, state.height + 1,
                                     MulDiv(10, state.dpi, 96), MulDiv(10, state.dpi, 96));
    SetWindowRgn(hwnd, region, FALSE);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
    // A menu on a touch screen must be usable by finger: opt in to WM_TOUCH and
    // handle tap-down (highlight) / tap-up (commit) in popupProc.
    RegisterTouchWindow(hwnd, 0);

    nc::preparePopupFade(hwnd, 40);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);
    // Capture the mouse so a click anywhere outside the menu dismisses it, even
    // when the popup could not take the foreground.
    SetCapture(hwnd);
    InvalidateRect(hwnd, nullptr, TRUE);
    UpdateWindow(hwnd);
    nc::startPopupFade(hwnd, 100, 0, 255);

    MSG msg;
    while (state.running && GetMessageW(&msg, nullptr, 0, 0)) {
        if (msg.message == WM_QUIT) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        // Keyboard is handled here rather than in the window proc so menu
        // navigation works even if the popup never receives focus.
        if (msg.message == WM_KEYDOWN) {
            switch (msg.wParam) {
                case VK_ESCAPE:
                    state.running = false;
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    break;
                case VK_RETURN:
                    commit(state, hwnd);
                    break;
                case VK_UP:
                    moveSelection(state, hwnd, -1);
                    break;
                case VK_DOWN:
                    moveSelection(state, hwnd, 1);
                    break;
                default:
                    break;
            }
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (GetCapture() == hwnd) ReleaseCapture();
    if (IsWindow(hwnd)) DestroyWindow(hwnd);

    DeleteObject(state.font);
    return state.chosen;
}

MenuProbe probeMenuPopup(const MenuItem *items, int count, const Theme &theme) {
    MenuProbe probe;
    if (!items || count <= 0) return probe;

    HDC screen = GetDC(nullptr);
    State state;
    state.items = items;
    state.count = count;
    state.theme = theme;
    const int dpi = GetDeviceCaps(screen, LOGPIXELSY);
    state.dpi = dpi > 0 ? dpi : 96;
    state.font = createMenuFont(theme, state.dpi);
    computeLayout(state, screen);

    // What the painter will actually select: the height and the TrueType flag are
    // read back from GDI, not from the request, because a missing family silently
    // substitutes a bitmap face and that substitution is the bug being guarded.
    HGDIOBJ previous = SelectObject(screen, state.font);
    if (previous && previous != HGDI_ERROR) {
        TEXTMETRICW metrics{};
        if (GetTextMetricsW(screen, &metrics)) {
            probe.fontHeight = static_cast<int>(metrics.tmHeight);
            probe.fontIsTrueType = metrics.tmPitchAndFamily & TMPF_TRUETYPE ? true : false;
        }
        SelectObject(screen, previous);
    }

    probe.width = state.width;
    probe.height = state.height;
    probe.firstRowHeight = state.itemHeight.empty() ? 0 : state.itemHeight[0];

    // Hit test the first item from three places: over it, left of the menu, and
    // right of it. The last two must report "no row" — the coordinate-only hit
    // test highlighted a row for a cursor that was never horizontally over it.
    if (!state.itemTop.empty()) {
        const int rowY = state.itemTop[0] + state.itemHeight[0] / 2;
        probe.rowInsideMenu = hitTest(state, POINT{state.width / 2, rowY});
        probe.rowAboveMenu = hitTest(state, POINT{-10, rowY});
        probe.rowPastRight = hitTest(state, POINT{state.width + 10, rowY});
    }

    ReleaseDC(nullptr, screen);
    DeleteObject(state.font);
    return probe;
}

}  // namespace nc
