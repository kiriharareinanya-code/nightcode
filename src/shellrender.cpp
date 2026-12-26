#include "shellrender.hpp"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "icons.hpp"
#include "shellutil.hpp"

namespace nc {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

using D2D1CreateFactoryFn = HRESULT(WINAPI *)(D2D1_FACTORY_TYPE, REFIID,
                                              const D2D1_FACTORY_OPTIONS *, void **);
using DWriteCreateFactoryFn = HRESULT(WINAPI *)(DWRITE_FACTORY_TYPE, REFIID, IUnknown **);

D2D1_COLOR_F toD2DColor(Rgba c) {
    return D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f);
}

inline uint32_t premulPixel(Rgba c, int coverage255) {
    const int a = (static_cast<int>(c.a) * coverage255 + 127) / 255;
    if (a <= 0) return 0;
    const uint32_t r = static_cast<uint32_t>((c.r * a + 127) / 255);
    const uint32_t g = static_cast<uint32_t>((c.g * a + 127) / 255);
    const uint32_t b = static_cast<uint32_t>((c.b * a + 127) / 255);
    return (static_cast<uint32_t>(a) << 24) | (r << 16) | (g << 8) | b;
}

float sdRoundBox(float px, float py, float halfW, float halfH, float r) {
    const float qx = std::fabs(px) - (halfW - r);
    const float qy = std::fabs(py) - (halfH - r);
    const float ox = std::max(qx, 0.0f);
    const float oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
}

float sdSegment(float px, float py, float ax, float ay, float bx, float by) {
    const float pax = px - ax, pay = py - ay;
    const float bax = bx - ax, bay = by - ay;
    const float denom = bax * bax + bay * bay;
    const float h = denom > 1e-6f ? std::clamp((pax * bax + pay * bay) / denom, 0.0f, 1.0f) : 0.0f;
    const float dx = pax - bax * h;
    const float dy = pay - bay * h;
    return std::sqrt(dx * dx + dy * dy);
}

float normalizeAngle0To2Pi(float a) {
    a = std::fmod(a, kTwoPi);
    if (a < 0.0f) a += kTwoPi;
    return a;
}

bool angleInClockwiseArc(float angle, float start, float sweep) {
    if (sweep >= kTwoPi - 1e-4f) return true;
    if (sweep <= 0.0f) return false;
    const float rel = normalizeAngle0To2Pi(angle - start);
    return rel <= sweep;
}

inline int styleIndex(TextStyle s) { return static_cast<int>(s); }

}  // namespace

ShellRenderer::~ShellRenderer() { shutdown(); }

bool ShellRenderer::init(Backend requested) {
    shutdown();
    if (requested == Backend::Direct2D) {
        d2dMod_ = LoadLibraryW(L"d2d1.dll");
        dwMod_ = LoadLibraryW(L"dwrite.dll");
        auto createD2D = d2dMod_ ? reinterpret_cast<D2D1CreateFactoryFn>(
                                       GetProcAddress(d2dMod_, "D2D1CreateFactory"))
                                 : nullptr;
        auto createDW = dwMod_ ? reinterpret_cast<DWriteCreateFactoryFn>(
                                     GetProcAddress(dwMod_, "DWriteCreateFactory"))
                               : nullptr;
        if (createD2D && createDW) {
            D2D1_FACTORY_OPTIONS opts{};
            if (SUCCEEDED(createD2D(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory),
                                    &opts, reinterpret_cast<void **>(&d2dFactory_))) &&
                SUCCEEDED(createDW(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown **>(&dwFactory_)))) {
                backend_ = Backend::Direct2D;
                return true;
            }
        }
        // Clean fallback to pure GDI if Direct2D/DirectWrite cannot be loaded.
        if (dwFactory_) { dwFactory_->Release(); dwFactory_ = nullptr; }
        if (d2dFactory_) { d2dFactory_->Release(); d2dFactory_ = nullptr; }
        if (dwMod_) { FreeLibrary(dwMod_); dwMod_ = nullptr; }
        if (d2dMod_) { FreeLibrary(d2dMod_); d2dMod_ = nullptr; }
    }
    backend_ = Backend::Gdi;
    return true;
}

void ShellRenderer::shutdown() {
    discardDeviceResources();
    releaseGdiFonts();
    releaseD2DFormats();
    releaseScratchDC();
    textWidthCache_.clear();
    if (dwFactory_) { dwFactory_->Release(); dwFactory_ = nullptr; }
    if (d2dFactory_) { d2dFactory_->Release(); d2dFactory_ = nullptr; }
    if (dwMod_) { FreeLibrary(dwMod_); dwMod_ = nullptr; }
    if (d2dMod_) { FreeLibrary(d2dMod_); d2dMod_ = nullptr; }
    backend_ = Backend::Gdi;
}

void ShellRenderer::setDpi(int dpi) { dpi_ = std::max(48, dpi); }
void ShellRenderer::setTheme(const Theme &theme) { theme_ = theme; }
void ShellRenderer::setAssetDir(const std::wstring &dir) { assetDir_ = dir; }

void ShellRenderer::releaseGdiFonts() {
    for (int i = 0; i < styleIndex(TextStyle::Count); ++i) {
        if (gdiFonts_[i]) {
            DeleteObject(gdiFonts_[i]);
            gdiFonts_[i] = nullptr;
        }
    }
}

void ShellRenderer::releaseD2DFormats() {
    for (int i = 0; i < styleIndex(TextStyle::Count); ++i) {
        if (dwFormats_[i]) {
            dwFormats_[i]->Release();
            dwFormats_[i] = nullptr;
        }
    }
}

void ShellRenderer::releaseIconCaches() {
    for (auto &entry : gdiIcons_) {
        if (entry.second.bitmap) DeleteObject(entry.second.bitmap);
    }
    gdiIcons_.clear();
    for (auto &entry : d2dIcons_) {
        if (entry.second) entry.second->Release();
    }
    d2dIcons_.clear();
}

void ShellRenderer::discardDeviceResources() {
    releaseIconCaches();
    releaseScratchDC();
    if (brush_) { brush_->Release(); brush_ = nullptr; }
    if (roundStroke_) { roundStroke_->Release(); roundStroke_ = nullptr; }
    if (renderTarget_) { renderTarget_->Release(); renderTarget_ = nullptr; }
}

void ShellRenderer::releaseScratchDC() {
    if (scratchDC_) {
        if (scratchOld_) SelectObject(scratchDC_, scratchOld_);
        DeleteDC(scratchDC_);
        scratchDC_ = nullptr;
        scratchOld_ = nullptr;
    }
    if (scratchBmp_) {
        DeleteObject(scratchBmp_);
        scratchBmp_ = nullptr;
    }
    scratchBits_ = nullptr;
    scratchW_ = 0;
    scratchH_ = 0;
}

void ShellRenderer::ensureScratchDC(HDC refDC, int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (scratchDC_ && scratchBmp_ && scratchBits_ && scratchW_ >= width && scratchH_ >= height) {
        return;
    }
    const int allocW = std::max(width, std::min(scratchW_, 512));
    const int allocH = std::max(height, std::min(scratchH_, 512));
    releaseScratchDC();
    scratchDC_ = CreateCompatibleDC(refDC);
    if (!scratchDC_) return;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = allocW;
    info.bmiHeader.biHeight = -allocH;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    scratchBmp_ = CreateDIBSection(scratchDC_, &info, DIB_RGB_COLORS, &scratchBits_, nullptr, 0);
    if (!scratchBmp_ || !scratchBits_) {
        releaseScratchDC();
        return;
    }
    scratchOld_ = SelectObject(scratchDC_, scratchBmp_);
    scratchW_ = allocW;
    scratchH_ = allocH;
}

bool ShellRenderer::ensureD2DTarget() {
    if (!isDirect2D() || !d2dFactory_) return false;
    if (renderTarget_) return true;
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    if (FAILED(d2dFactory_->CreateDCRenderTarget(&props, &renderTarget_))) return false;
    if (FAILED(renderTarget_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_))) {
        renderTarget_->Release();
        renderTarget_ = nullptr;
        return false;
    }
    if (!roundStroke_) {
        const D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
            D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_SOLID, 0.0f);
        d2dFactory_->CreateStrokeStyle(sp, nullptr, 0, &roundStroke_);
    }
    return true;
}

void ShellRenderer::rebuildFonts(const std::wstring &uiFontFamily, bool isCjkLocale) {
    uiFontFamily_ = uiFontFamily.empty() ? L"Segoe UI" : uiFontFamily;
    isCjk_ = isCjkLocale;
    textWidthCache_.clear();
    releaseGdiFonts();
    releaseD2DFormats();

    const float base = static_cast<float>(theme_.uiFontSizePx);
    const struct {
        TextStyle id;
        const wchar_t *family;
        float sizeDip;
        int gdiWeight;
        DWRITE_FONT_WEIGHT dwWeight;
        bool italic;
        bool center;
    } specs[] = {
        {TextStyle::Ui, uiFontFamily_.c_str(), base, FW_NORMAL, DWRITE_FONT_WEIGHT_NORMAL, false, false},
        {TextStyle::UiItalic, uiFontFamily_.c_str(), base, FW_NORMAL, DWRITE_FONT_WEIGHT_NORMAL, true, false},
        {TextStyle::UiBold, uiFontFamily_.c_str(), base, FW_SEMIBOLD, DWRITE_FONT_WEIGHT_SEMI_BOLD, false, false},
        {TextStyle::UiSmall, uiFontFamily_.c_str(), base - 1.0f, FW_NORMAL, DWRITE_FONT_WEIGHT_NORMAL, false, false},
        {TextStyle::UiTiny, uiFontFamily_.c_str(), base - 2.0f, FW_NORMAL, DWRITE_FONT_WEIGHT_NORMAL, false, false},
        {TextStyle::UiTinyBold, uiFontFamily_.c_str(), base - 2.0f,
         isCjk_ ? FW_NORMAL : FW_BOLD,
         isCjk_ ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_BOLD, false, false},
        {TextStyle::UiDescription, uiFontFamily_.c_str(), base * 0.9f, FW_NORMAL, DWRITE_FONT_WEIGHT_NORMAL, false, false},
        {TextStyle::Section, uiFontFamily_.c_str(), static_cast<float>(theme_.sectionFontSizePx), FW_BOLD, DWRITE_FONT_WEIGHT_BOLD, false, false},
        {TextStyle::Icons, uiFontFamily_.c_str(), 16.0f, FW_NORMAL, DWRITE_FONT_WEIGHT_NORMAL, false, true},
        {TextStyle::Codicon, L"codicon", 16.0f, FW_NORMAL, DWRITE_FONT_WEIGHT_NORMAL, false, true},
        {TextStyle::Seti, L"seti", 15.0f, FW_NORMAL, DWRITE_FONT_WEIGHT_NORMAL, false, true},
    };

    for (const auto &s : specs) {
        const int idx = styleIndex(s.id);
        const int px = std::max(6, static_cast<int>(std::lround(s.sizeDip * dpi_ / 96.0f)));
        gdiFonts_[idx] = CreateFontW(-px, 0, 0, 0, s.gdiWeight, s.italic ? TRUE : FALSE,
                                     FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                     CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                     DEFAULT_PITCH | FF_SWISS, s.family);
        if (isDirect2D() && dwFactory_) {
            IDWriteTextFormat *fmt = nullptr;
            const float sizePx = s.sizeDip * static_cast<float>(dpi_) / 96.0f;
            if (SUCCEEDED(dwFactory_->CreateTextFormat(
                    s.family, nullptr, s.dwWeight,
                    s.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                    DWRITE_FONT_STRETCH_NORMAL, sizePx, L"zh-CN", &fmt)) &&
                fmt) {
                fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                fmt->SetTextAlignment(s.center ? DWRITE_TEXT_ALIGNMENT_CENTER
                                               : DWRITE_TEXT_ALIGNMENT_LEADING);
                fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                dwFormats_[idx] = fmt;
            }
        }
    }
}

bool ShellRenderer::beginFrame(HDC dc, const RECT &dirty, Rgba clearBg) {
    if (!dc) return false;
    dc_ = dc;
    dirty_ = dirty;
    inFrame_ = false;
    const int w = dirty.right - dirty.left;
    const int h = dirty.bottom - dirty.top;
    if (w <= 0 || h <= 0) return false;

    if (isDirect2D()) {
        if (!ensureD2DTarget()) return false;
        RECT target{0, 0, w, h};
        if (FAILED(renderTarget_->BindDC(dc, &target))) return false;
        renderTarget_->BeginDraw();
        renderTarget_->SetTransform(D2D1::Matrix3x2F::Translation(
            -static_cast<float>(dirty.left), -static_cast<float>(dirty.top)));
        renderTarget_->Clear(toD2DColor(clearBg));
        inFrame_ = true;
        return true;
    }

    // Pure GDI path: fill local target (0,0,w,h) then shift viewport origin so
    // all draw commands work in exact client-space coordinates.
    SetViewportOrgEx(dc_, 0, 0, nullptr);
    RECT local{0, 0, w, h};
    HBRUSH bgBrush = CreateSolidBrush(RGB(clearBg.r, clearBg.g, clearBg.b));
    FillRect(dc_, &local, bgBrush);
    DeleteObject(bgBrush);
    SetViewportOrgEx(dc_, -dirty.left, -dirty.top, nullptr);
    SetBkMode(dc_, TRANSPARENT);
    gdiClipStack_.clear();
    inFrame_ = true;
    return true;
}

void ShellRenderer::endFrame() {
    if (!inFrame_) return;
    inFrame_ = false;
    if (isDirect2D()) {
        if (renderTarget_) {
            const HRESULT hr = renderTarget_->EndDraw();
            if (hr == D2DERR_RECREATE_TARGET) discardDeviceResources();
        }
    } else if (dc_) {
        while (!gdiClipStack_.empty()) {
            RestoreDC(dc_, gdiClipStack_.back());
            gdiClipStack_.pop_back();
        }
        SetViewportOrgEx(dc_, 0, 0, nullptr);
    }
    dc_ = nullptr;
}

void ShellRenderer::alphaBlendDib(int dstX, int dstY, int w, int h, const uint32_t *premulBgra,
                                  BYTE constAlpha) {
    if (!dc_ || w <= 0 || h <= 0 || !premulBgra) return;
    ensureScratchDC(dc_, w, h);
    if (!scratchDC_ || !scratchBits_) return;
    auto *dst = static_cast<uint32_t *>(scratchBits_);
    for (int y = 0; y < h; ++y) {
        std::memcpy(dst + static_cast<size_t>(y) * scratchW_,
                    premulBgra + static_cast<size_t>(y) * w,
                    static_cast<size_t>(w) * sizeof(uint32_t));
    }
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = constAlpha;
    bf.AlphaFormat = AC_SRC_ALPHA;
    AlphaBlend(dc_, dstX, dstY, w, h, scratchDC_, 0, 0, w, h, bf);
}

void ShellRenderer::drawGdiShape(int dstX, int dstY, int w, int h, const uint32_t *premulBgra) {
    alphaBlendDib(dstX, dstY, w, h, premulBgra, 255);
}

void ShellRenderer::fillRect(const RECT &r, Rgba color) {
    if (!inFrame_ || r.right <= r.left || r.bottom <= r.top || color.a == 0) return;
    if (isDirect2D()) {
        brush_->SetColor(toD2DColor(color));
        renderTarget_->FillRectangle(
            D2D1::RectF(static_cast<float>(r.left), static_cast<float>(r.top),
                        static_cast<float>(r.right), static_cast<float>(r.bottom)),
            brush_);
        return;
    }
    if (color.a >= 255) {
        HBRUSH brush = CreateSolidBrush(RGB(color.r, color.g, color.b));
        FillRect(dc_, &r, brush);
        DeleteObject(brush);
        return;
    }
    // Translucent rectangle via 1x1 premultiplied DIB stretched with AlphaBlend.
    ensureScratchDC(dc_, 1, 1);
    if (!scratchDC_ || !scratchBits_) return;
    static_cast<uint32_t *>(scratchBits_)[0] = premulPixel(color, 255);
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    AlphaBlend(dc_, r.left, r.top, r.right - r.left, r.bottom - r.top, scratchDC_, 0, 0, 1, 1, bf);
}

void ShellRenderer::fillRound(const RECT &r, Rgba color, float radiusPx) {
    if (!inFrame_ || r.right <= r.left || r.bottom <= r.top || color.a == 0) return;
    if (radiusPx <= 0.5f) {
        fillRect(r, color);
        return;
    }
    if (isDirect2D()) {
        brush_->SetColor(toD2DColor(color));
        renderTarget_->FillRoundedRectangle(
            D2D1::RoundedRect(
                D2D1::RectF(static_cast<float>(r.left), static_cast<float>(r.top),
                            static_cast<float>(r.right), static_cast<float>(r.bottom)),
                radiusPx, radiusPx),
            brush_);
        return;
    }
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;
    const float rad = std::min(radiusPx, std::min(w, h) * 0.5f);
    // For large solid/translucent pills or boxes, only AA the corner pixels to stay fast.
    if (color.a >= 255 && w > rad * 2 + 4 && h > rad * 2 + 4) {
        const int cr = static_cast<int>(std::ceil(rad));
        RECT midH{r.left + cr, r.top, r.right - cr, r.bottom};
        RECT midV{r.left, r.top + cr, r.right, r.bottom - cr};
        HBRUSH brush = CreateSolidBrush(RGB(color.r, color.g, color.b));
        FillRect(dc_, &midH, brush);
        FillRect(dc_, &midV, brush);
        DeleteObject(brush);
        // Rasterize the 4 corner squares (each cr x cr) using 2x2 AA.
        std::vector<uint32_t> corner(static_cast<size_t>(cr) * cr, 0);
        const float halfW = w * 0.5f;
        const float halfH = h * 0.5f;
        const int corners[4][2] = {{0, 0}, {w - cr, 0}, {0, h - cr}, {w - cr, h - cr}};
        for (const auto &c : corners) {
            for (int y = 0; y < cr; ++y) {
                for (int x = 0; x < cr; ++x) {
                    const float px = (c[0] + x + 0.5f) - halfW;
                    const float py = (c[1] + y + 0.5f) - halfH;
                    const float d = sdRoundBox(px, py, halfW, halfH, rad);
                    const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                    corner[static_cast<size_t>(y) * cr + x] =
                        premulPixel(color, static_cast<int>(std::lround(cov * 255.0f)));
                }
            }
            drawGdiShape(r.left + c[0], r.top + c[1], cr, cr, corner.data());
        }
        return;
    }
    std::vector<uint32_t> buf(static_cast<size_t>(w) * h, 0);
    const float halfW = w * 0.5f;
    const float halfH = h * 0.5f;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float d = sdRoundBox((x + 0.5f) - halfW, (y + 0.5f) - halfH, halfW, halfH, rad);
            const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f) {
                buf[static_cast<size_t>(y) * w + x] =
                    premulPixel(color, static_cast<int>(std::lround(cov * 255.0f)));
            }
        }
    }
    drawGdiShape(r.left, r.top, w, h, buf.data());
}

void ShellRenderer::drawRoundRect(const RECT &r, Rgba color, float radiusPx, float strokeWidth) {
    if (!inFrame_ || r.right <= r.left || r.bottom <= r.top || color.a == 0) return;
    if (isDirect2D()) {
        brush_->SetColor(toD2DColor(color));
        renderTarget_->DrawRoundedRectangle(
            D2D1::RoundedRect(
                D2D1::RectF(static_cast<float>(r.left) + 0.5f, static_cast<float>(r.top) + 0.5f,
                            static_cast<float>(r.right) - 0.5f,
                            static_cast<float>(r.bottom) - 0.5f),
                radiusPx, radiusPx),
            brush_, strokeWidth);
        return;
    }
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;
    const float halfStroke = strokeWidth * 0.5f;
    const float halfW = w * 0.5f - halfStroke;
    const float halfH = h * 0.5f - halfStroke;
    const float rad = std::min(radiusPx, std::min(halfW, halfH));
    // Fast path for larger boxes: draw the 4 straight edges + 4 small corner tiles.
    if (w > 24 && h > 24 && strokeWidth <= 1.5f) {
        const int cr = std::max(2, static_cast<int>(std::ceil(rad + strokeWidth)));
        const int sw = std::max(1, static_cast<int>(std::lround(strokeWidth)));
        if (w > cr * 2) {
            fillRect(RECT{r.left + cr, r.top, r.right - cr, r.top + sw}, color);
            fillRect(RECT{r.left + cr, r.bottom - sw, r.right - cr, r.bottom}, color);
        }
        if (h > cr * 2) {
            fillRect(RECT{r.left, r.top + cr, r.left + sw, r.bottom - cr}, color);
            fillRect(RECT{r.right - sw, r.top + cr, r.right, r.bottom - cr}, color);
        }
        std::vector<uint32_t> corner(static_cast<size_t>(cr) * cr, 0);
        const int corners[4][2] = {{0, 0}, {w - cr, 0}, {0, h - cr}, {w - cr, h - cr}};
        for (const auto &c : corners) {
            for (int y = 0; y < cr; ++y) {
                for (int x = 0; x < cr; ++x) {
                    const float px = (c[0] + x + 0.5f) - w * 0.5f;
                    const float py = (c[1] + y + 0.5f) - h * 0.5f;
                    const float d = std::fabs(sdRoundBox(px, py, halfW, halfH, rad)) - halfStroke;
                    const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                    corner[static_cast<size_t>(y) * cr + x] =
                        premulPixel(color, static_cast<int>(std::lround(cov * 255.0f)));
                }
            }
            drawGdiShape(r.left + c[0], r.top + c[1], cr, cr, corner.data());
        }
        return;
    }
    std::vector<uint32_t> buf(static_cast<size_t>(w) * h, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float d =
                std::fabs(sdRoundBox((x + 0.5f) - w * 0.5f, (y + 0.5f) - h * 0.5f, halfW, halfH,
                                     rad)) -
                halfStroke;
            const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f) {
                buf[static_cast<size_t>(y) * w + x] =
                    premulPixel(color, static_cast<int>(std::lround(cov * 255.0f)));
            }
        }
    }
    drawGdiShape(r.left, r.top, w, h, buf.data());
}

void ShellRenderer::drawLine(float x1, float y1, float x2, float y2, Rgba color, float width) {
    if (!inFrame_ || color.a == 0 || width <= 0.0f) return;
    if (isDirect2D()) {
        brush_->SetColor(toD2DColor(color));
        renderTarget_->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), brush_, width,
                                roundStroke_);
        return;
    }
    // Axis-aligned fast path.
    const float halfW = width * 0.5f;
    if (std::fabs(x1 - x2) < 0.01f) {
        const int top = static_cast<int>(std::lround(std::min(y1, y2)));
        const int bottom = static_cast<int>(std::lround(std::max(y1, y2)));
        const int left = static_cast<int>(std::lround(x1 - halfW));
        const int right = std::max(left + 1, static_cast<int>(std::lround(x1 + halfW)));
        if (bottom > top) fillRect(RECT{left, top, right, bottom}, color);
        return;
    }
    if (std::fabs(y1 - y2) < 0.01f) {
        const int left = static_cast<int>(std::lround(std::min(x1, x2)));
        const int right = static_cast<int>(std::lround(std::max(x1, x2)));
        const int top = static_cast<int>(std::lround(y1 - halfW));
        const int bottom = std::max(top + 1, static_cast<int>(std::lround(y1 + halfW)));
        if (right > left) fillRect(RECT{left, top, right, bottom}, color);
        return;
    }
    // Diagonal AA segment (used by commit graph branch connectors).
    const int pad = static_cast<int>(std::ceil(halfW + 1.5f));
    const int x0 = static_cast<int>(std::floor(std::min(x1, x2))) - pad;
    const int y0 = static_cast<int>(std::floor(std::min(y1, y2))) - pad;
    const int xMax = static_cast<int>(std::ceil(std::max(x1, x2))) + pad;
    const int yMax = static_cast<int>(std::ceil(std::max(y1, y2))) + pad;
    const int w = xMax - x0;
    const int h = yMax - y0;
    if (w <= 0 || h <= 0 || w * h > 512 * 512) return;
    std::vector<uint32_t> buf(static_cast<size_t>(w) * h, 0);
    for (int y = 0; y < h; ++y) {
        const float py = y0 + y + 0.5f;
        for (int x = 0; x < w; ++x) {
            const float px = x0 + x + 0.5f;
            const float d = sdSegment(px, py, x1, y1, x2, y2) - halfW;
            const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f) {
                buf[static_cast<size_t>(y) * w + x] =
                    premulPixel(color, static_cast<int>(std::lround(cov * 255.0f)));
            }
        }
    }
    drawGdiShape(x0, y0, w, h, buf.data());
}

void ShellRenderer::fillEllipse(float cx, float cy, float rx, float ry, Rgba color) {
    if (!inFrame_ || rx <= 0.0f || ry <= 0.0f || color.a == 0) return;
    if (isDirect2D()) {
        brush_->SetColor(toD2DColor(color));
        renderTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), brush_);
        return;
    }
    const int x0 = static_cast<int>(std::floor(cx - rx)) - 1;
    const int y0 = static_cast<int>(std::floor(cy - ry)) - 1;
    const int w = static_cast<int>(std::ceil(cx + rx)) + 1 - x0;
    const int h = static_cast<int>(std::ceil(cy + ry)) + 1 - y0;
    if (w <= 0 || h <= 0 || w * h > 256 * 256) return;
    std::vector<uint32_t> buf(static_cast<size_t>(w) * h, 0);
    const float avgR = (rx + ry) * 0.5f;
    for (int y = 0; y < h; ++y) {
        const float dy = (y0 + y + 0.5f - cy) / ry;
        for (int x = 0; x < w; ++x) {
            const float dx = (x0 + x + 0.5f - cx) / rx;
            const float d = (std::sqrt(dx * dx + dy * dy) - 1.0f) * avgR;
            const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f) {
                buf[static_cast<size_t>(y) * w + x] =
                    premulPixel(color, static_cast<int>(std::lround(cov * 255.0f)));
            }
        }
    }
    drawGdiShape(x0, y0, w, h, buf.data());
}

void ShellRenderer::drawEllipse(float cx, float cy, float rx, float ry, Rgba color,
                                float strokeWidth) {
    if (!inFrame_ || rx <= 0.0f || ry <= 0.0f || color.a == 0 || strokeWidth <= 0.0f) return;
    if (isDirect2D()) {
        brush_->SetColor(toD2DColor(color));
        renderTarget_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), brush_,
                                   strokeWidth, roundStroke_);
        return;
    }
    const float halfS = strokeWidth * 0.5f;
    const int x0 = static_cast<int>(std::floor(cx - rx - halfS)) - 1;
    const int y0 = static_cast<int>(std::floor(cy - ry - halfS)) - 1;
    const int w = static_cast<int>(std::ceil(cx + rx + halfS)) + 1 - x0;
    const int h = static_cast<int>(std::ceil(cy + ry + halfS)) + 1 - y0;
    if (w <= 0 || h <= 0 || w * h > 256 * 256) return;
    std::vector<uint32_t> buf(static_cast<size_t>(w) * h, 0);
    const float avgR = (rx + ry) * 0.5f;
    for (int y = 0; y < h; ++y) {
        const float dy = (y0 + y + 0.5f - cy) / ry;
        for (int x = 0; x < w; ++x) {
            const float dx = (x0 + x + 0.5f - cx) / rx;
            const float d = std::fabs((std::sqrt(dx * dx + dy * dy) - 1.0f) * avgR) - halfS;
            const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f) {
                buf[static_cast<size_t>(y) * w + x] =
                    premulPixel(color, static_cast<int>(std::lround(cov * 255.0f)));
            }
        }
    }
    drawGdiShape(x0, y0, w, h, buf.data());
}

void ShellRenderer::drawArc(float cx, float cy, float radius, float startRad, float sweepRad,
                            Rgba color, float strokeWidth) {
    if (!inFrame_ || radius <= 0.0f || sweepRad <= 0.001f || color.a == 0 || strokeWidth <= 0.0f) {
        return;
    }
    if (sweepRad >= kTwoPi - 0.001f) {
        drawEllipse(cx, cy, radius, radius, color, strokeWidth);
        return;
    }
    if (isDirect2D()) {
        const float endRad = startRad + sweepRad;
        const D2D1_POINT_2F start{cx + radius * std::cos(startRad),
                                  cy + radius * std::sin(startRad)};
        const D2D1_POINT_2F end{cx + radius * std::cos(endRad),
                                cy + radius * std::sin(endRad)};
        const D2D1_ARC_SEGMENT arc{end, D2D1_SIZE_F{radius, radius}, 0.0f,
                                   D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                   sweepRad > kPi ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL};
        ID2D1PathGeometry *path = nullptr;
        if (d2dFactory_ && SUCCEEDED(d2dFactory_->CreatePathGeometry(&path)) && path) {
            ID2D1GeometrySink *sink = nullptr;
            if (SUCCEEDED(path->Open(&sink)) && sink) {
                sink->BeginFigure(start, D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddArc(arc);
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->Close();
                sink->Release();
                brush_->SetColor(toD2DColor(color));
                renderTarget_->DrawGeometry(path, brush_, strokeWidth, roundStroke_);
            }
            path->Release();
        }
        return;
    }
    const float halfS = strokeWidth * 0.5f;
    const int x0 = static_cast<int>(std::floor(cx - radius - halfS)) - 2;
    const int y0 = static_cast<int>(std::floor(cy - radius - halfS)) - 2;
    const int w = static_cast<int>(std::ceil(cx + radius + halfS)) + 2 - x0;
    const int h = static_cast<int>(std::ceil(cy + radius + halfS)) + 2 - y0;
    if (w <= 0 || h <= 0 || w * h > 256 * 256) return;
    const float sx = cx + radius * std::cos(startRad);
    const float sy = cy + radius * std::sin(startRad);
    const float endRad = startRad + sweepRad;
    const float ex = cx + radius * std::cos(endRad);
    const float ey = cy + radius * std::sin(endRad);
    std::vector<uint32_t> buf(static_cast<size_t>(w) * h, 0);
    for (int y = 0; y < h; ++y) {
        const float py = y0 + y + 0.5f;
        for (int x = 0; x < w; ++x) {
            const float px = x0 + x + 0.5f;
            const float dx = px - cx;
            const float dy = py - cy;
            const float angle = std::atan2(dy, dx);
            float d = 0.0f;
            if (angleInClockwiseArc(angle, startRad, sweepRad)) {
                d = std::fabs(std::sqrt(dx * dx + dy * dy) - radius) - halfS;
            } else {
                const float ds = std::hypot(px - sx, py - sy);
                const float de = std::hypot(px - ex, py - ey);
                d = std::min(ds, de) - halfS;
            }
            const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f) {
                buf[static_cast<size_t>(y) * w + x] =
                    premulPixel(color, static_cast<int>(std::lround(cov * 255.0f)));
            }
        }
    }
    drawGdiShape(x0, y0, w, h, buf.data());
}

void ShellRenderer::pushClip(const RECT &r) {
    if (!inFrame_) return;
    if (isDirect2D()) {
        renderTarget_->PushAxisAlignedClip(
            D2D1::RectF(static_cast<float>(r.left), static_cast<float>(r.top),
                        static_cast<float>(r.right), static_cast<float>(r.bottom)),
            D2D1_ANTIALIAS_MODE_ALIASED);
        return;
    }
    const int saved = SaveDC(dc_);
    gdiClipStack_.push_back(saved);
    IntersectClipRect(dc_, r.left, r.top, r.right, r.bottom);
}

void ShellRenderer::popClip() {
    if (!inFrame_) return;
    if (isDirect2D()) {
        renderTarget_->PopAxisAlignedClip();
        return;
    }
    if (!gdiClipStack_.empty()) {
        RestoreDC(dc_, gdiClipStack_.back());
        gdiClipStack_.pop_back();
    }
}

void ShellRenderer::drawText(const std::wstring &text, TextStyle style, Rgba color,
                             float x, float y, float w, float h, bool centerH) {
    if (!inFrame_ || text.empty() || w <= 0.0f || h <= 0.0f) return;
    const int idx = styleIndex(style);
    if (isDirect2D()) {
        IDWriteTextFormat *fmt = dwFormats_[idx];
        if (!fmt) return;
        brush_->SetColor(toD2DColor(color));
        renderTarget_->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt,
                                D2D1::RectF(x, y, x + w, y + h), brush_,
                                D2D1_DRAW_TEXT_OPTIONS_CLIP);
        return;
    }
    HFONT font = gdiFonts_[idx];
    if (!font) return;
    HGDIOBJ oldFont = SelectObject(dc_, font);
    SetTextColor(dc_, RGB(color.r, color.g, color.b));
    RECT rc{static_cast<LONG>(std::floor(x)), static_cast<LONG>(std::floor(y)),
            static_cast<LONG>(std::ceil(x + w)), static_cast<LONG>(std::ceil(y + h))};
    UINT flags = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX;
    if (centerH || style == TextStyle::Icons || style == TextStyle::Codicon ||
        style == TextStyle::Seti) {
        flags |= DT_CENTER;
    } else {
        flags |= DT_LEFT;
    }
    DrawTextW(dc_, text.c_str(), static_cast<int>(text.size()), &rc, flags);
    SelectObject(dc_, oldFont);
}

void ShellRenderer::drawTextSized(const std::wstring &text, float sizeDip, Rgba color,
                                  float x, float y, float w, float h) {
    if (!inFrame_ || text.empty() || w <= 0.0f || h <= 0.0f || sizeDip <= 0.0f) return;
    if (isDirect2D() && dwFactory_) {
        IDWriteTextFormat *fmt = nullptr;
        const float sizePx = sizeDip * static_cast<float>(dpi_) / 96.0f;
        if (SUCCEEDED(dwFactory_->CreateTextFormat(
                uiFontFamily_.c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sizePx, L"zh-CN", &fmt)) &&
            fmt) {
            fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            brush_->SetColor(toD2DColor(color));
            renderTarget_->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt,
                                    D2D1::RectF(x, y, x + w, y + h), brush_,
                                    D2D1_DRAW_TEXT_OPTIONS_CLIP);
            fmt->Release();
        }
        return;
    }
    const int px = std::max(6, static_cast<int>(std::lround(sizeDip * dpi_ / 96.0f)));
    HFONT font = CreateFontW(-px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, uiFontFamily_.c_str());
    if (!font) return;
    HGDIOBJ oldFont = SelectObject(dc_, font);
    SetTextColor(dc_, RGB(color.r, color.g, color.b));
    RECT rc{static_cast<LONG>(std::floor(x)), static_cast<LONG>(std::floor(y)),
            static_cast<LONG>(std::ceil(x + w)), static_cast<LONG>(std::ceil(y + h))};
    DrawTextW(dc_, text.c_str(), static_cast<int>(text.size()), &rc,
              DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    SelectObject(dc_, oldFont);
    DeleteObject(font);
}

float ShellRenderer::measureText(TextStyle style, const std::wstring &text) {
    if (text.empty()) return 0.0f;
    const int idx = styleIndex(style);
    std::wstring key = std::to_wstring(idx);
    key.push_back(L'\x1f');
    key += text;
    if (auto it = textWidthCache_.find(key); it != textWidthCache_.end()) return it->second;

    float width = 0.0f;
    if (isDirect2D() && dwFactory_ && dwFormats_[idx]) {
        IDWriteTextLayout *layout = nullptr;
        if (SUCCEEDED(dwFactory_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                                                   dwFormats_[idx], 4096.0f, 256.0f, &layout)) &&
            layout) {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(layout->GetMetrics(&metrics))) {
                width = metrics.widthIncludingTrailingWhitespace;
            }
            layout->Release();
        }
    } else if (gdiFonts_[idx]) {
        HDC ref = dc_ ? dc_ : GetDC(nullptr);
        HGDIOBJ oldFont = SelectObject(ref, gdiFonts_[idx]);
        SIZE sz{};
        if (GetTextExtentPoint32W(ref, text.c_str(), static_cast<int>(text.size()), &sz)) {
            width = static_cast<float>(sz.cx);
        }
        SelectObject(ref, oldFont);
        if (!dc_) ReleaseDC(nullptr, ref);
    }
    textWidthCache_[key] = width;
    return width;
}

std::wstring ShellRenderer::elideText(const std::wstring &text, TextStyle style, float maxWidth) {
    if (maxWidth <= 0.0f) return {};
    if (measureText(style, text) <= maxWidth) return text;
    const std::wstring ellipsis = L"\u2026";
    const float ellipsisWidth = measureText(style, ellipsis);
    if (ellipsisWidth > maxWidth) return {};
    size_t low = 0;
    size_t high = text.size();
    while (low < high) {
        const size_t mid = (low + high + 1) / 2;
        if (measureText(style, text.substr(0, mid)) + ellipsisWidth <= maxWidth) {
            low = mid;
        } else {
            high = mid - 1;
        }
    }
    return text.substr(0, low) + ellipsis;
}

const ShellRenderer::GdiIconEntry *ShellRenderer::loadGdiIcon(const std::string &name,
                                                              const std::string &variant,
                                                              int sizeDip) {
    const int rasterSize = std::max(1, scalePx(sizeDip));
    const std::wstring key = shell::widen(name) + L"-" + shell::widen(variant) + L"-" +
                             std::to_wstring(rasterSize);
    auto it = gdiIcons_.find(key);
    if (it != gdiIcons_.end()) return it->second.bitmap ? &it->second : nullptr;

    GdiIconEntry entry{};
    int width = 0;
    int height = 0;
    const unsigned char *pixels = nullptr;
    if (name == "logo") {
        pixels = loadMonochromeSvgPremultiplied(assetDir_, "\\svg\\logo.svg", rasterSize,
                                                Rgba{0, 0, 0, 255}, 0.30f, &width, &height);
    } else {
        pixels = loadIconPremultiplied(assetDir_, name.c_str(), variant.c_str(), rasterSize,
                                       &width, &height);
    }
    if (pixels && width > 0 && height > 0) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void *bits = nullptr;
        entry.bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (entry.bitmap && bits) {
            const size_t bytes = static_cast<size_t>(width) * height * 4;
            std::memcpy(bits, pixels, bytes);
            entry.width = width;
            entry.height = height;
            entry.alpha.resize(static_cast<size_t>(width) * height);
            for (size_t i = 0; i < entry.alpha.size(); ++i) {
                entry.alpha[i] = pixels[i * 4 + 3];
            }
        }
    }
    auto inserted = gdiIcons_.emplace(key, std::move(entry));
    return inserted.first->second.bitmap ? &inserted.first->second : nullptr;
}

ID2D1Bitmap *ShellRenderer::loadD2DIcon(const std::string &name, const std::string &variant,
                                        int sizeDip) {
    if (!renderTarget_) return nullptr;
    const int rasterSize = std::max(1, scalePx(sizeDip));
    const std::wstring key = shell::widen(name) + L"-" + shell::widen(variant) + L"-" +
                             std::to_wstring(rasterSize);
    auto it = d2dIcons_.find(key);
    if (it != d2dIcons_.end()) return it->second;

    ID2D1Bitmap *bitmap = nullptr;
    int width = 0;
    int height = 0;
    const unsigned char *pixels = nullptr;
    if (name == "logo") {
        pixels = loadMonochromeSvgPremultiplied(assetDir_, "\\svg\\logo.svg", rasterSize,
                                                Rgba{0, 0, 0, 255}, 0.30f, &width, &height);
    } else {
        pixels = loadIconPremultiplied(assetDir_, name.c_str(), variant.c_str(), rasterSize,
                                       &width, &height);
    }
    if (pixels && width > 0 && height > 0) {
        const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        renderTarget_->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(width), static_cast<UINT32>(height)), pixels,
            static_cast<UINT32>(width) * 4, &props, &bitmap);
    }
    d2dIcons_[key] = bitmap;
    return bitmap;
}

bool ShellRenderer::hasIcon(const std::string &name, bool active, int sizeDip) {
    const std::string variant = active ? "active" : "normal";
    if (!isDirect2D()) return loadGdiIcon(name, variant, sizeDip) != nullptr;
    if (renderTarget_) return loadD2DIcon(name, variant, sizeDip) != nullptr;
    const int rasterSize = std::max(1, scalePx(sizeDip));
    int width = 0;
    int height = 0;
    if (name == "logo") {
        return loadMonochromeSvgPremultiplied(assetDir_, "\\svg\\logo.svg", rasterSize,
                                              Rgba{0, 0, 0, 255}, 0.30f, &width,
                                              &height) != nullptr;
    }
    return loadIconPremultiplied(assetDir_, name.c_str(), variant.c_str(), rasterSize, &width,
                                 &height) != nullptr;
}

void ShellRenderer::drawIconTinted(const std::string &name, const RECT &box, Rgba tint,
                                   int sizeDip, float opacity) {
    if (!inFrame_) return;
    const float cx = static_cast<float>(box.left + box.right) * 0.5f;
    const float cy = static_cast<float>(box.top + box.bottom) * 0.5f;
    const float w = static_cast<float>(scalePx(sizeDip));
    const float h = static_cast<float>(scalePx(sizeDip));
    if (isDirect2D()) {
        ID2D1Bitmap *bitmap = loadD2DIcon(name, "active", sizeDip);
        if (!bitmap) return;
        const D2D1_RECT_F dest = D2D1::RectF(cx - w * 0.5f, cy - h * 0.5f, cx + w * 0.5f,
                                             cy + h * 0.5f);
        const float alpha = std::clamp(static_cast<float>(tint.a) / 255.0f * opacity, 0.0f, 1.0f);
        brush_->SetColor(D2D1::ColorF(tint.r / 255.0f, tint.g / 255.0f, tint.b / 255.0f, alpha));
        const D2D1_ANTIALIAS_MODE prev = renderTarget_->GetAntialiasMode();
        renderTarget_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        renderTarget_->FillOpacityMask(bitmap, brush_, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &dest);
        renderTarget_->SetAntialiasMode(prev);
        return;
    }
    const GdiIconEntry *icon = loadGdiIcon(name, "active", sizeDip);
    if (!icon || icon->alpha.empty()) return;
    const size_t count = static_cast<size_t>(icon->width) * icon->height;
    std::vector<uint32_t> tinted(count);
    const float aScale = std::clamp(static_cast<float>(tint.a) / 255.0f * opacity, 0.0f, 1.0f);
    for (size_t i = 0; i < count; ++i) {
        const int a = static_cast<int>(std::lround(icon->alpha[i] * aScale));
        tinted[i] = premulPixel(Rgba{tint.r, tint.g, tint.b, 255}, a);
    }
    const int dstX = static_cast<int>(std::lround(cx - icon->width * 0.5f));
    const int dstY = static_cast<int>(std::lround(cy - icon->height * 0.5f));
    alphaBlendDib(dstX, dstY, icon->width, icon->height, tinted.data(), 255);
}

void ShellRenderer::drawIconVariant(const std::string &name, const RECT &box,
                                    const std::string &variant, int sizeDip, float opacity) {
    if (!inFrame_) return;
    if (name != "logo" && name.rfind("seti-", 0) != 0) {
        if (variant == "active") {
            drawIconTinted(name, box, theme_.iconForeground, sizeDip, opacity);
            return;
        }
        if (variant == "muted") {
            drawIconTinted(name, box, theme_.iconForeground, sizeDip, opacity * 0.8f);
            return;
        }
        if (variant == "normal") {
            drawIconTinted(name, box, theme_.descriptionForeground, sizeDip, opacity);
            return;
        }
    }
    const float cx = static_cast<float>(box.left + box.right) * 0.5f;
    const float cy = static_cast<float>(box.top + box.bottom) * 0.5f;
    const float w = static_cast<float>(scalePx(sizeDip));
    const float h = static_cast<float>(scalePx(sizeDip));
    if (isDirect2D()) {
        ID2D1Bitmap *bitmap = loadD2DIcon(name, variant, sizeDip);
        if (!bitmap) return;
        renderTarget_->DrawBitmap(bitmap, D2D1::RectF(cx - w * 0.5f, cy - h * 0.5f,
                                                      cx + w * 0.5f, cy + h * 0.5f),
                                  opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        return;
    }
    const GdiIconEntry *icon = loadGdiIcon(name, variant, sizeDip);
    if (!icon || !icon->bitmap) return;
    HDC mem = CreateCompatibleDC(dc_);
    if (!mem) return;
    HGDIOBJ old = SelectObject(mem, icon->bitmap);
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = static_cast<BYTE>(std::clamp(std::lround(opacity * 255.0f), 0L, 255L));
    bf.AlphaFormat = AC_SRC_ALPHA;
    const int dstX = static_cast<int>(std::lround(cx - icon->width * 0.5f));
    const int dstY = static_cast<int>(std::lround(cy - icon->height * 0.5f));
    AlphaBlend(dc_, dstX, dstY, icon->width, icon->height, mem, 0, 0, icon->width, icon->height, bf);
    SelectObject(mem, old);
    DeleteDC(mem);
}

void ShellRenderer::drawIconBitmap(const std::string &name, const RECT &box, bool active,
                                   int sizeDip) {
    drawIconVariant(name, box, active ? "active" : "normal", sizeDip);
}

void ShellRenderer::drawIconBox(const std::string &name, const RECT &dest, bool active,
                                int sizeDip) {
    if (!inFrame_ || dest.right <= dest.left || dest.bottom <= dest.top) return;
    const std::string variant = active ? "active" : "normal";
    if (isDirect2D()) {
        ID2D1Bitmap *bitmap = loadD2DIcon(name, variant, sizeDip);
        if (!bitmap) return;
        renderTarget_->DrawBitmap(
            bitmap,
            D2D1::RectF(static_cast<float>(dest.left), static_cast<float>(dest.top),
                        static_cast<float>(dest.right), static_cast<float>(dest.bottom)),
            1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        return;
    }
    const GdiIconEntry *icon = loadGdiIcon(name, variant, sizeDip);
    if (!icon || !icon->bitmap) return;
    HDC mem = CreateCompatibleDC(dc_);
    if (!mem) return;
    HGDIOBJ old = SelectObject(mem, icon->bitmap);
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    AlphaBlend(dc_, dest.left, dest.top, dest.right - dest.left, dest.bottom - dest.top,
               mem, 0, 0, icon->width, icon->height, bf);
    SelectObject(mem, old);
    DeleteDC(mem);
}

}  // namespace nc
