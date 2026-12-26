#include "anim.hpp"

#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace nc {
namespace {

bool g_animEnabledInit = false;
bool g_animEnabled = true;

void initAnimFlag() {
    if (g_animEnabledInit) return;
    g_animEnabledInit = true;
    const char *env = std::getenv("NIGHTCODE_NO_ANIM");
    if (env && env[0] == '1') g_animEnabled = false;
}

constexpr UINT_PTR kFadeSubclassId = 0x5F41;
constexpr UINT_PTR kFadeTimerId = 0x5F41;

struct PopupFadeState {
    uint64_t startMs = 0;
    int durationMs = 110;
    int startAlpha = 40;
    int targetAlpha = 255;
    int finalX = 0;
    int finalY = 0;
    int slideDyPx = 0;
    bool moveWindow = false;
};

LRESULT CALLBACK popupFadeSubclass(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                   UINT_PTR idSubclass, DWORD_PTR refData) {
    auto *state = reinterpret_cast<PopupFadeState *>(refData);
    if (msg == WM_TIMER && wParam == kFadeTimerId && state) {
        const uint64_t now = GetTickCount64();
        const float rawT = state->durationMs > 0
                               ? static_cast<float>(now - state->startMs) /
                                     static_cast<float>(state->durationMs)
                               : 1.0f;
        const float t = std::clamp(rawT, 0.0f, 1.0f);
        const float e = easeOutCubic(t);
        const int alpha = std::clamp(
            static_cast<int>(std::lround(state->startAlpha + (state->targetAlpha - state->startAlpha) * e)),
            0, 255);
        SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(alpha), LWA_ALPHA);
        if (state->moveWindow) {
            const int y = state->finalY + static_cast<int>(std::lround(state->slideDyPx * (1.0f - e)));
            SetWindowPos(hwnd, nullptr, state->finalX, y, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (t >= 1.0f) {
            KillTimer(hwnd, kFadeTimerId);
            if (state->moveWindow) {
                SetWindowPos(hwnd, nullptr, state->finalX, state->finalY, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(std::clamp(state->targetAlpha, 0, 255)),
                                       LWA_ALPHA);
            RemoveWindowSubclass(hwnd, popupFadeSubclass, idSubclass);
            delete state;
        }
        return 0;
    }
    if (msg == WM_NCDESTROY && state) {
        KillTimer(hwnd, kFadeTimerId);
        RemoveWindowSubclass(hwnd, popupFadeSubclass, idSubclass);
        delete state;
        return DefSubclassProc(hwnd, msg, wParam, lParam);
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void ensureLayeredStyle(HWND hwnd) {
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_LAYERED) == 0) {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exStyle | WS_EX_LAYERED);
    }
}

}  // namespace

bool animationsEnabled() {
    initAnimFlag();
    return g_animEnabled;
}

void setAnimationsEnabled(bool enabled) {
    g_animEnabledInit = true;
    g_animEnabled = enabled;
}

float easeOutCubic(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float inv = 1.0f - t;
    return 1.0f - inv * inv * inv;
}

float easeOutQuad(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float inv = 1.0f - t;
    return 1.0f - inv * inv;
}

Rgba lerpColor(Rgba a, Rgba b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    auto mix = [t](uint8_t x, uint8_t y) -> uint8_t {
        return static_cast<uint8_t>(std::clamp(
            static_cast<int>(std::lround(x + (y - x) * t)), 0, 255));
    };
    return Rgba{mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), mix(a.a, b.a)};
}

void Tween::snap(float v) {
    from = v;
    to = v;
    value = v;
    durationMs = 0;
    startMs = 0;
    active = false;
}

void Tween::start(float target, int durMs, uint64_t nowMs) {
    if (!animationsEnabled() || durMs <= 0 || std::fabs(target - value) < 1e-4f) {
        snap(target);
        return;
    }
    if (active && std::fabs(target - to) < 1e-4f) return;
    from = value;
    to = target;
    durationMs = durMs;
    startMs = nowMs;
    active = true;
}

bool Tween::step(uint64_t nowMs) {
    if (!active) return false;
    const float rawT = durationMs > 0 && nowMs >= startMs
                           ? static_cast<float>(nowMs - startMs) / static_cast<float>(durationMs)
                           : (nowMs < startMs ? 0.0f : 1.0f);
    const float t = std::clamp(rawT, 0.0f, 1.0f);
    const float prev = value;
    value = from + (to - from) * easeOutCubic(t);
    if (t >= 1.0f) {
        value = to;
        active = false;
        return true;
    }
    return std::fabs(value - prev) > 1e-5f || active;
}

void SmoothScrollState::reset() {
    targetLines = 0.0;
    currentLines = 0.0;
    lastMs = 0;
    active = false;
}

void SmoothScrollState::addDelta(double deltaLines, int currentFirstLine, int maxFirstLine,
                                 uint64_t nowMs) {
    maxFirstLine = std::max(0, maxFirstLine);
    if (!active) {
        currentLines = static_cast<double>(currentFirstLine);
        targetLines = static_cast<double>(currentFirstLine);
        lastMs = nowMs;
        active = true;
    }
    targetLines = std::clamp(targetLines + deltaLines, 0.0, static_cast<double>(maxFirstLine));
    if (std::fabs(targetLines - currentLines) < 0.01) {
        currentLines = targetLines;
        active = false;
    }
}

int SmoothScrollState::step(uint64_t nowMs, int currentFirstLine, int maxFirstLine) {
    if (!active) return 0;
    maxFirstLine = std::max(0, maxFirstLine);
    targetLines = std::clamp(targetLines, 0.0, static_cast<double>(maxFirstLine));
    const double dt = std::clamp(
        nowMs >= lastMs ? static_cast<double>(nowMs - lastMs) : 16.0, 1.0, 64.0);
    lastMs = nowMs;

    const double prev = currentLines;
    // Fast, crisp exponential decay (~95% settled in ~135 ms).
    const double factor = 1.0 - std::exp(-dt / 45.0);
    currentLines += (targetLines - currentLines) * factor;
    if (std::fabs(targetLines - currentLines) < 0.05) {
        currentLines = targetLines;
        active = false;
    }

    const int desiredLine = std::clamp(static_cast<int>(std::lround(currentLines)), 0, maxFirstLine);
    const int prevLine = static_cast<int>(std::lround(prev));
    if (!active) return desiredLine - currentFirstLine;
    return desiredLine - prevLine;
}

void preparePopupFade(HWND hwnd, int startAlpha) {
#ifdef NIGHTCODE_TEST_BUILD
    (void)hwnd;
    (void)startAlpha;
#else
    if (!hwnd || !IsWindow(hwnd)) return;
    stopPopupFade(hwnd);
    if (!animationsEnabled()) {
        const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (exStyle & WS_EX_LAYERED) {
            SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        }
        return;
    }
    ensureLayeredStyle(hwnd);
    SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(std::clamp(startAlpha, 0, 255)),
                               LWA_ALPHA);
#endif
}

void startPopupFade(HWND hwnd, int durationMs, int slideDyPx, int targetAlpha) {
#ifdef NIGHTCODE_TEST_BUILD
    (void)hwnd;
    (void)durationMs;
    (void)slideDyPx;
    (void)targetAlpha;
#else
    if (!hwnd || !IsWindow(hwnd)) return;
    stopPopupFade(hwnd);
    targetAlpha = std::clamp(targetAlpha, 0, 255);
    if (!animationsEnabled() || durationMs <= 0) {
        const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (exStyle & WS_EX_LAYERED) {
            SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(targetAlpha), LWA_ALPHA);
        }
        return;
    }
    ensureLayeredStyle(hwnd);
    RECT rect{};
    GetWindowRect(hwnd, &rect);
    auto *state = new PopupFadeState();
    state->startMs = GetTickCount64();
    state->durationMs = durationMs;
    state->startAlpha = std::min(40, targetAlpha);
    state->targetAlpha = targetAlpha;
    state->finalX = rect.left;
    state->finalY = rect.top;
    state->slideDyPx = slideDyPx;
    state->moveWindow = (slideDyPx != 0);

    SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(state->startAlpha), LWA_ALPHA);
    if (state->moveWindow) {
        SetWindowPos(hwnd, nullptr, state->finalX, state->finalY + state->slideDyPx, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (!SetWindowSubclass(hwnd, popupFadeSubclass, kFadeSubclassId,
                           reinterpret_cast<DWORD_PTR>(state))) {
        if (state->moveWindow) {
            SetWindowPos(hwnd, nullptr, state->finalX, state->finalY, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(targetAlpha), LWA_ALPHA);
        delete state;
        return;
    }
    SetTimer(hwnd, kFadeTimerId, 16, nullptr);
#endif
}

void stopPopupFade(HWND hwnd) {
#ifdef NIGHTCODE_TEST_BUILD
    (void)hwnd;
#else
    if (!hwnd || !IsWindow(hwnd)) return;
    DWORD_PTR refData = 0;
    if (GetWindowSubclass(hwnd, popupFadeSubclass, kFadeSubclassId, &refData)) {
        auto *state = reinterpret_cast<PopupFadeState *>(refData);
        KillTimer(hwnd, kFadeTimerId);
        RemoveWindowSubclass(hwnd, popupFadeSubclass, kFadeSubclassId);
        if (state) {
            if (state->moveWindow) {
                SetWindowPos(hwnd, nullptr, state->finalX, state->finalY, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(std::clamp(state->targetAlpha, 0, 255)),
                                       LWA_ALPHA);
            delete state;
        }
    }
#endif
}

}  // namespace nc
