#pragma once

#include <windows.h>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "theme.hpp"

struct ID2D1Factory;
struct ID2D1DCRenderTarget;
struct ID2D1SolidColorBrush;
struct ID2D1StrokeStyle;
struct ID2D1Bitmap;
struct IDWriteFactory;
struct IDWriteTextFormat;

namespace nc {

enum class TextStyle : int {
    Ui = 0,
    UiItalic,
    UiBold,
    UiSmall,
    UiTiny,
    UiTinyBold,
    UiDescription,
    Section,
    Icons,
    Codicon,
    Seti,
    Count
};

// Dual-backend shell renderer:
//   - Backend::Gdi (default): zero Direct2D/DirectWrite/D3D11 DLLs loaded;
//     ClearType GDI fonts + AlphaBlend premultiplied DIBs + 4x supersampled AA
//     curves/arcs/rounded rects.
//   - Backend::Direct2D (opt-in via --directwrite / NIGHTCODE_DIRECTWRITE=1):
//     dynamically loads d2d1.dll and dwrite.dll via LoadLibraryW.
class ShellRenderer {
public:
    enum class Backend { Gdi, Direct2D };

    ShellRenderer() = default;
    ~ShellRenderer();
    ShellRenderer(const ShellRenderer &) = delete;
    ShellRenderer &operator=(const ShellRenderer &) = delete;

    bool init(Backend requested);
    void shutdown();
    bool isDirect2D() const { return backend_ == Backend::Direct2D; }

    void setDpi(int dpi);
    void setTheme(const Theme &theme);
    void setAssetDir(const std::wstring &dir);
    void rebuildFonts(const std::wstring &uiFontFamily, bool isCjkLocale);
    void discardDeviceResources();

    // Begins/ends painting into `dc`. Coordinates passed to all draw methods are
    // in client-space device pixels; `dirty` defines the sub-rect mapped to (0,0)
    // inside `dc`.
    bool beginFrame(HDC dc, const RECT &dirty, Rgba clearBg);
    void endFrame();

    void fillRect(const RECT &r, Rgba color);
    void fillRound(const RECT &r, Rgba color, float radiusPx);
    void drawRoundRect(const RECT &r, Rgba color, float radiusPx, float strokeWidth = 1.0f);
    void drawLine(float x1, float y1, float x2, float y2, Rgba color, float width = 1.0f);
    void fillEllipse(float cx, float cy, float rx, float ry, Rgba color);
    void drawEllipse(float cx, float cy, float rx, float ry, Rgba color, float strokeWidth = 1.0f);
    void drawArc(float cx, float cy, float radius, float startRad, float sweepRad,
                 Rgba color, float strokeWidth);

    void pushClip(const RECT &r);
    void popClip();

    void drawText(const std::wstring &text, TextStyle style, Rgba color,
                  float x, float y, float w, float h, bool centerH = false);
    void drawTextSized(const std::wstring &text, float sizeDip, Rgba color,
                       float x, float y, float w, float h);
    float measureText(TextStyle style, const std::wstring &text);
    std::wstring elideText(const std::wstring &text, TextStyle style, float maxWidth);

    bool hasIcon(const std::string &name, bool active, int sizeDip = 16);
    void drawIconTinted(const std::string &name, const RECT &box, Rgba tint,
                        int sizeDip = 16, float opacity = 1.0f);
    void drawIconVariant(const std::string &name, const RECT &box, const std::string &variant,
                         int sizeDip = 16, float opacity = 1.0f);
    void drawIconBitmap(const std::string &name, const RECT &box, bool active, int sizeDip = 16);
    void drawIconBox(const std::string &name, const RECT &dest, bool active, int sizeDip);

private:
    int scalePx(int dip) const { return MulDiv(dip, dpi_, 96); }
    void releaseGdiFonts();
    void releaseD2DFormats();
    void releaseIconCaches();
    bool ensureD2DTarget();
    void ensureScratchDC(HDC refDC, int width, int height);
    void releaseScratchDC();
    void alphaBlendDib(int dstX, int dstY, int w, int h, const uint32_t *premulBgra,
                       BYTE constAlpha = 255);

    struct GdiIconEntry {
        HBITMAP bitmap = nullptr;
        int width = 0;
        int height = 0;
        std::vector<uint8_t> alpha;  // for tinted monochrome codicons
    };
    const GdiIconEntry *loadGdiIcon(const std::string &name, const std::string &variant,
                                    int sizeDip);
    ID2D1Bitmap *loadD2DIcon(const std::string &name, const std::string &variant, int sizeDip);
    void drawGdiShape(int dstX, int dstY, int w, int h, const uint32_t *premulBgra);

    Backend backend_ = Backend::Gdi;
    int dpi_ = 96;
    Theme theme_{};
    std::wstring assetDir_;
    std::wstring uiFontFamily_;
    bool isCjk_ = false;

    // Active frame state.
    HDC dc_ = nullptr;
    RECT dirty_{};
    bool inFrame_ = false;
    std::vector<int> gdiClipStack_;

    // GDI resources.
    HFONT gdiFonts_[static_cast<int>(TextStyle::Count)] = {};
    HDC scratchDC_ = nullptr;
    HBITMAP scratchBmp_ = nullptr;
    HGDIOBJ scratchOld_ = nullptr;
    void *scratchBits_ = nullptr;
    int scratchW_ = 0;
    int scratchH_ = 0;
    std::map<std::wstring, GdiIconEntry> gdiIcons_;

    // Dynamically loaded Direct2D / DirectWrite resources (null in pure GDI mode).
    HMODULE d2dMod_ = nullptr;
    HMODULE dwMod_ = nullptr;
    ID2D1Factory *d2dFactory_ = nullptr;
    IDWriteFactory *dwFactory_ = nullptr;
    ID2D1DCRenderTarget *renderTarget_ = nullptr;
    ID2D1SolidColorBrush *brush_ = nullptr;
    ID2D1StrokeStyle *roundStroke_ = nullptr;
    IDWriteTextFormat *dwFormats_[static_cast<int>(TextStyle::Count)] = {};
    std::map<std::wstring, ID2D1Bitmap *> d2dIcons_;

    // Shared measurement cache.
    std::map<std::wstring, float> textWidthCache_;
};

}  // namespace nc
