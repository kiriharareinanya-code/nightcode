// NightCode - side-by-side diff editor (see diffview.hpp).
#include "diffview.hpp"

#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <cstdlib>
#include <string>

#include "ILexer.h"
#include "Lexilla.h"
#include "Scintilla.h"
#include "i18n.hpp"
#include "icons.hpp"
#include "syntax.hpp"

namespace nc {
namespace {

constexpr int kPaneGap = 1;         // the divider between the two panes
constexpr int kMarkerLine = 0;      // Scintilla marker slot for added/removed line background
constexpr int kMarkerFiller = 1;    // Scintilla marker slot for alignment filler rows
constexpr int kMarkerGutterBar = 2; // Scintilla marker slot for VS Code '+' / '−' gutter bar
constexpr int kStyleLineNum = 240;  // custom margin text style (avoids Lexilla styles 0..kStyleCount)

// Blends a translucent theme colour over the editor background, because Scintilla
// markers and margins take an opaque COLORREF.
Rgba blendOver(const Rgba &colour, const Rgba &background) {
    const float alpha = static_cast<float>(colour.a) / 255.0f;
    auto mix = [alpha](int top, int bottom) {
        return static_cast<uint8_t>(static_cast<float>(top) * alpha +
                                    static_cast<float>(bottom) * (1.0f - alpha));
    };
    return Rgba{mix(colour.r, background.r), mix(colour.g, background.g),
                mix(colour.b, background.b), 255};
}

}  // namespace

DiffViewer::~DiffViewer() {
    if (editBrush_) {
        DeleteObject(editBrush_);
        editBrush_ = nullptr;
    }
    if (window_) DestroyWindow(window_);
}

bool DiffViewer::create(HWND parent, const std::wstring &assetDir) {
    parent_ = parent;
    assetDir_ = assetDir;
    if (!window_) {
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.style = CS_HREDRAW | CS_VREDRAW;
            wc.lpfnWndProc = windowProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = L"NC_DiffViewer";
            if (!RegisterClassExW(&wc)) return false;
            registered = true;
        }
        window_ = CreateWindowExW(0, L"NC_DiffViewer", L"", WS_CHILD | WS_CLIPCHILDREN,
                                  0, 0, 100, 100, parent, nullptr, GetModuleHandleW(nullptr),
                                  nullptr);
        if (!window_) return false;
        SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    }
    if (!left_.editor) createPane(left_);
    if (!right_.editor) createPane(right_);
    return left_.editor && right_.editor;
}

void DiffViewer::createPane(Pane &pane) {
    pane.editor = CreateWindowExW(0, L"Scintilla", L"", WS_CHILD | WS_VISIBLE,
                                  0, 0, 100, 100, window_, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
    if (!pane.editor) return;
    SetWindowSubclass(pane.editor, paneProc, 1, reinterpret_cast<DWORD_PTR>(this));
    SendMessageW(pane.editor, SCI_SETREADONLY, 1, 0);
    SendMessageW(pane.editor, SCI_SETWRAPMODE, SC_WRAP_NONE, 0);
    SendMessageW(pane.editor, SCI_SETCODEPAGE, SC_CP_UTF8, 0);
    // Pure GDI by default; DirectWriteDC is opt-in via --directwrite / NIGHTCODE_DIRECTWRITE=1.
    const bool useDw = useDirectWrite_ ||
                       (std::getenv("NIGHTCODE_DIRECTWRITE") != nullptr &&
                        std::getenv("NIGHTCODE_GDI") == nullptr);
    SendMessageW(pane.editor, SCI_SETTECHNOLOGY,
                 useDw ? SC_TECHNOLOGY_DIRECTWRITEDC : SC_TECHNOLOGY_DEFAULT, 0);
    // Margin 0: real original/modified line numbers (right-aligned text so filler rows stay blank).
    SendMessageW(pane.editor, SCI_SETMARGINTYPEN, 0, SC_MARGIN_RTEXT);
    SendMessageW(pane.editor, SCI_SETMARGINLEFT, 0, 0);
    SendMessageW(pane.editor, SCI_SETMARGINRIGHT, 0, 0);
    SendMessageW(pane.editor, SCI_SETMARGINWIDTHN, 0, 0);
    // Margin 1: 3 px VS Code diff gutter bar (green for added/changed, red for removed/changed).
    SendMessageW(pane.editor, SCI_SETMARGINTYPEN, 1, SC_MARGIN_SYMBOL);
    SendMessageW(pane.editor, SCI_SETMARGINMASKN, 1, 1 << kMarkerGutterBar);
    SendMessageW(pane.editor, SCI_SETMARGINWIDTHN, 1, MulDiv(4, dpi_, 96));
    // Margin 2+: unused, zero width.
    SendMessageW(pane.editor, SCI_SETMARGINTYPEN, 2, SC_MARGIN_SYMBOL);
    SendMessageW(pane.editor, SCI_SETMARGINWIDTHN, 2, 0);
    // Hide native white Win32 scrollbars; we paint VS Code's 14 px overview ruler instead.
    SendMessageW(pane.editor, SCI_SETVSCROLLBAR, 0, 0);
    SendMessageW(pane.editor, SCI_SETHSCROLLBAR, 0, 0);
    SendMessageW(pane.editor, SCI_SETCARETWIDTH, 0, 0);
    SendMessageW(pane.editor, SCI_SETMOUSEDWELLTIME, 0, 0);
    SendMessageW(pane.editor, SCI_SETSCROLLWIDTHTRACKING, 1, 0);
    SendMessageW(pane.editor, SCI_SETSCROLLWIDTH, 1, 0);
    applyPaneConfig(pane, &pane == &right_);
}

void DiffViewer::setTheme(const Theme &theme) {
    theme_ = theme;
    if (editBrush_) {
        DeleteObject(editBrush_);
        editBrush_ = nullptr;
    }
    if (left_.editor) applyPaneConfig(left_, false);
    if (right_.editor) applyPaneConfig(right_, true);
    if (left_.editor) fillPane(left_, false);
    if (right_.editor) fillPane(right_, true);
    if (window_) InvalidateRect(window_, nullptr, TRUE);
}

void DiffViewer::setDpi(int dpi) {
    dpi_ = dpi > 0 ? dpi : 96;
    for (Pane *pane : {&left_, &right_}) {
        if (!pane->editor) continue;
        applyPaneConfig(*pane, pane == &right_);
        fillPane(*pane, pane == &right_);
    }
    layout(area_);
}

void DiffViewer::setCloseHandler(std::function<void()> handler) {
    closeHandler_ = std::move(handler);
}

void DiffViewer::setFileSelectHandler(std::function<void(int)> handler) {
    fileSelectHandler_ = std::move(handler);
}

void DiffViewer::setFileDiff(int index, DiffResult diff) {
    if (index < 0 || index >= static_cast<int>(files_.size())) return;
    files_[static_cast<size_t>(index)].diff = std::move(diff);
    files_[static_cast<size_t>(index)].loaded = true;
    if (index == selectedFile_) {
        diff_ = files_[static_cast<size_t>(index)].diff;
        added_ = diff_.added;
        removed_ = diff_.removed;
        fillPane(left_, false);
        fillPane(right_, true);
        if (window_) InvalidateRect(window_, nullptr, TRUE);
    }
}

void DiffViewer::updateLanguageForTitle(const std::wstring &fileName) {
    const LanguageId detected = fileName.empty() ? LanguageId::PlainText : languageIdForPath(fileName);
    if (detected == language_) return;
    language_ = detected;
    if (left_.editor) applyPaneConfig(left_, false);
    if (right_.editor) applyPaneConfig(right_, true);
}

void DiffViewer::applyPaneConfig(Pane &pane, bool modified) {
    if (!pane.editor) return;
    const std::string font = theme_.editorFont;
    // Scintilla takes fractional points (hundredths of a point), matching main.cpp.
    const int hundredths = MulDiv(theme_.editorFontSizePx, 7200, dpi_ > 0 ? dpi_ : 96);

    SendMessageW(pane.editor, SCI_STYLESETFONT, STYLE_DEFAULT,
                 reinterpret_cast<LPARAM>(font.c_str()));
    SendMessageW(pane.editor, SCI_STYLESETSIZEFRACTIONAL, STYLE_DEFAULT,
                 static_cast<LPARAM>(hundredths));
    SendMessageW(pane.editor, SCI_STYLESETBACK, STYLE_DEFAULT,
                 static_cast<LPARAM>(theme_.editorBackground.colorref()));
    SendMessageW(pane.editor, SCI_STYLESETFORE, STYLE_DEFAULT,
                 static_cast<LPARAM>(theme_.editorForeground.colorref()));
    SendMessageW(pane.editor, SCI_STYLECLEARALL, 0, 0);

    // Load the real Lexilla lexer for this file's language.
    const LanguageDef &def = language(language_);
    Scintilla::ILexer5 *lexer = def.lexer ? ::CreateLexer(def.lexer) : nullptr;
    if (!lexer) lexer = ::CreateLexer("null");
    if (lexer) {
        SendMessageW(pane.editor, SCI_SETILEXER, 0, reinterpret_cast<LPARAM>(lexer));
    }
    for (int set = 0; set < 9; ++set) {
        if (!def.keywords[set]) continue;
        SendMessageW(pane.editor, SCI_SETKEYWORDS, static_cast<WPARAM>(set),
                     reinterpret_cast<LPARAM>(def.keywords[set]));
    }
    for (const LanguageProperty &property : def.properties) {
        if (!property.name) continue;
        SendMessageW(pane.editor, SCI_SETPROPERTY, reinterpret_cast<WPARAM>(property.name),
                     reinterpret_cast<LPARAM>(property.value));
    }

    // Apply VS Code theme token colors onto Lexilla style ids.
    for (int style = 0; style < kStyleCount; ++style) {
        const TokenStyle &ts = theme_.token(roleForStyle(language_, style));
        SendMessageW(pane.editor, SCI_STYLESETFONT, static_cast<WPARAM>(style),
                     reinterpret_cast<LPARAM>(font.c_str()));
        SendMessageW(pane.editor, SCI_STYLESETSIZEFRACTIONAL, static_cast<WPARAM>(style),
                     static_cast<LPARAM>(hundredths));
        SendMessageW(pane.editor, SCI_STYLESETFORE, static_cast<WPARAM>(style),
                     static_cast<LPARAM>(ts.foreground.colorref()));
        SendMessageW(pane.editor, SCI_STYLESETBACK, static_cast<WPARAM>(style),
                     static_cast<LPARAM>(theme_.editorBackground.colorref()));
        SendMessageW(pane.editor, SCI_STYLESETBOLD, static_cast<WPARAM>(style), ts.bold ? 1 : 0);
        SendMessageW(pane.editor, SCI_STYLESETITALIC, static_cast<WPARAM>(style), ts.italic ? 1 : 0);
    }

    // Selection color matches the main editor.
    SendMessageW(pane.editor, SCI_SETSELBACK, 1,
                 static_cast<LPARAM>(theme_.selectionBackground.colorref()));
    SendMessageW(pane.editor, SCI_SETSELFORE, 0, 0);

    // Custom styles for real line numbers (Margin 0) and '+' / '−' signs (Margin 1).
    auto setMarginStyle = [&](int styleId, COLORREF fore) {
        SendMessageW(pane.editor, SCI_STYLESETFONT, static_cast<WPARAM>(styleId),
                     reinterpret_cast<LPARAM>(font.c_str()));
        SendMessageW(pane.editor, SCI_STYLESETSIZEFRACTIONAL, static_cast<WPARAM>(styleId),
                     static_cast<LPARAM>(hundredths));
        SendMessageW(pane.editor, SCI_STYLESETBACK, static_cast<WPARAM>(styleId),
                     static_cast<LPARAM>(theme_.editorBackground.colorref()));
        SendMessageW(pane.editor, SCI_STYLESETFORE, static_cast<WPARAM>(styleId),
                     static_cast<LPARAM>(fore));
    };
    setMarginStyle(kStyleLineNum, theme_.lineNumberForeground.colorref());

    // 3 px solid gutter bar on margin 1 (VS Code diffEditor.inserted/removed gutter indicator).
    const Rgba gutterColour = modified ? theme_.gitAdded : theme_.gitDeleted;
    SendMessageW(pane.editor, SCI_MARKERDEFINE, kMarkerGutterBar, SC_MARK_LEFTRECT);
    SendMessageW(pane.editor, SCI_MARKERSETBACK, kMarkerGutterBar,
                 static_cast<LPARAM>(gutterColour.colorref()));
    SendMessageW(pane.editor, SCI_MARKERSETFORE, kMarkerGutterBar,
                 static_cast<LPARAM>(gutterColour.colorref()));
    SendMessageW(pane.editor, SCI_MARKERSETALPHA, kMarkerGutterBar, 255);

    // Align-filler row subtle tint (approximates VS Code diagonalFill).
    const Rgba filler = blendOver(Rgba{128, 128, 128, 28}, theme_.editorBackground);
    SendMessageW(pane.editor, SCI_MARKERDEFINE, kMarkerFiller, SC_MARK_BACKGROUND);
    SendMessageW(pane.editor, SCI_MARKERSETBACK, kMarkerFiller,
                 static_cast<LPARAM>(filler.colorref()));
    SendMessageW(pane.editor, SCI_MARKERSETALPHA, kMarkerFiller, 255);

    // Line-background marker. The theme colours are translucent, so they are
    // blended over the editor background to give Scintilla an opaque colour.
    const Rgba line = blendOver(modified ? theme_.diffInsertedLineBackground
                                        : theme_.diffRemovedLineBackground,
                                theme_.editorBackground);
    SendMessageW(pane.editor, SCI_MARKERDEFINE, kMarkerLine, SC_MARK_BACKGROUND);
    SendMessageW(pane.editor, SCI_MARKERSETBACK, kMarkerLine,
                 static_cast<LPARAM>(line.colorref()));
    SendMessageW(pane.editor, SCI_MARKERSETALPHA, kMarkerLine, 255);

    // Word-level highlights inside changed lines: Monaco paints these with
    // diffEditor.insertedTextBackground / removedTextBackground.
    const Rgba text = modified ? theme_.diffInsertedTextBackground
                               : theme_.diffRemovedTextBackground;
    SendMessageW(pane.editor, SCI_INDICSETSTYLE, 0, INDIC_ROUNDBOX);
    SendMessageW(pane.editor, SCI_INDICSETFORE, 0, static_cast<LPARAM>(text.colorref()));
    SendMessageW(pane.editor, SCI_INDICSETUNDER, 0, 1);
    SendMessageW(pane.editor, SCI_INDICSETALPHA, 0, text.a);
    SendMessageW(pane.editor, SCI_INDICSETOUTLINEALPHA, 0, 0);

    SendMessageW(pane.editor, SCI_COLOURISE, 0, -1);
}

void DiffViewer::fillPane(Pane &pane, bool modified) {
    if (!pane.editor) return;
    // One line per diff row on both sides, so the panes stay 1:1 and the scroll
    // position can be copied across.
    std::string text;
    text.reserve(diff_.rows.size() * 32);
    int maxLineNo = 1;
    for (const DiffRow &row : diff_.rows) {
        text += modified ? row.rightText : row.text;
        text.push_back('\n');
        const int ln = modified ? row.rightLine : row.leftLine;
        if (ln + 1 > maxLineNo) maxLineNo = ln + 1;
    }

    SendMessageW(pane.editor, WM_SETREDRAW, FALSE, 0);
    SendMessageW(pane.editor, SCI_SETREADONLY, 0, 0);
    SendMessageW(pane.editor, SCI_CLEARALL, 0, 0);
    SendMessageW(pane.editor, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(text.c_str()));
    SendMessageW(pane.editor, SCI_EMPTYUNDOBUFFER, 0, 0);
    SendMessageW(pane.editor, SCI_SETREADONLY, 1, 0);
    SendMessageW(pane.editor, SCI_MARKERDELETEALL, kMarkerLine, 0);
    SendMessageW(pane.editor, SCI_MARKERDELETEALL, kMarkerFiller, 0);
    SendMessageW(pane.editor, SCI_MARKERDELETEALL, kMarkerGutterBar, 0);
    SendMessageW(pane.editor, SCI_MARGINTEXTCLEARALL, 0, 0);
    SendMessageW(pane.editor, SCI_SETINDICATORCURRENT, 0, 0);
    SendMessageW(pane.editor, SCI_INDICATORCLEARRANGE, 0,
                 static_cast<LPARAM>(text.size()));

    // Compute real line number column width from maxLineNo digits.
    const std::string maxDigits = std::to_string(std::max(100, maxLineNo));
    const int numWidth = static_cast<int>(SendMessageW(
        pane.editor, SCI_TEXTWIDTH, kStyleLineNum,
        reinterpret_cast<LPARAM>(maxDigits.c_str()))) + MulDiv(14, dpi_, 96);
    SendMessageW(pane.editor, SCI_SETMARGINWIDTHN, 0, numWidth);
    SendMessageW(pane.editor, SCI_SETMARGINWIDTHN, 1, MulDiv(4, dpi_, 96));

    size_t rowOffset = 0;
    for (size_t index = 0; index < diff_.rows.size(); ++index) {
        const DiffRow &row = diff_.rows[index];
        const int lineNo = modified ? row.rightLine : row.leftLine;
        const bool isFiller = (lineNo < 0);
        if (isFiller) {
            SendMessageW(pane.editor, SCI_MARKERADD, static_cast<WPARAM>(index), kMarkerFiller);
        } else {
            const std::string numStr = std::to_string(lineNo + 1);
            SendMessageW(pane.editor, SCI_MARGINSETTEXT, static_cast<WPARAM>(index),
                         reinterpret_cast<LPARAM>(numStr.c_str()));
            SendMessageW(pane.editor, SCI_MARGINSETSTYLE, static_cast<WPARAM>(index), kStyleLineNum);
        }

        const bool mark = modified ? (row.kind == DiffRow::Kind::Added ||
                                      row.kind == DiffRow::Kind::Changed)
                                   : (row.kind == DiffRow::Kind::Removed ||
                                      row.kind == DiffRow::Kind::Changed);
        if (mark) {
            SendMessageW(pane.editor, SCI_MARKERADD,
                         static_cast<WPARAM>(index), kMarkerLine);
            SendMessageW(pane.editor, SCI_MARKERADD,
                         static_cast<WPARAM>(index), kMarkerGutterBar);
        }
        if (row.kind == DiffRow::Kind::Changed) {
            const std::vector<DiffSpan> &spans = modified ? row.rightSpans : row.leftSpans;
            for (const DiffSpan &span : spans) {
                if (span.end <= span.start) continue;
                SendMessageW(pane.editor, SCI_INDICATORFILLRANGE,
                             static_cast<WPARAM>(rowOffset + static_cast<size_t>(span.start)),
                             static_cast<LPARAM>(span.end - span.start));
            }
        }
        rowOffset += (modified ? row.rightText.size() : row.text.size()) + 1;
    }
    SendMessageW(pane.editor, SCI_COLOURISE, 0, -1);
    SendMessageW(pane.editor, SCI_SETFIRSTVISIBLELINE, 0, 0);
    SendMessageW(pane.editor, SCI_GOTOPOS, 0, 0);
    SendMessageW(pane.editor, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(pane.editor, nullptr, TRUE);
}

void DiffViewer::open(const std::wstring &title, const std::wstring &subtitle,
                      const DiffResult &diff) {
    title_ = title;
    subtitle_ = subtitle;
    files_.clear();
    selectedFile_ = 0;
    fileHover_ = -1;
    fileRowRects_.clear();
    diff_ = diff;
    added_ = diff.added;
    removed_ = diff.removed;
    updateLanguageForTitle(title_);
    fillPane(left_, false);
    fillPane(right_, true);
    layout(area_);
    if (window_) InvalidateRect(window_, nullptr, TRUE);
}

void DiffViewer::openFiles(const std::wstring &title, const std::wstring &subtitle,
                           std::vector<DiffFileEntry> files, int selected) {
    title_ = title;
    subtitle_ = subtitle;
    files_ = std::move(files);
    if (files_.empty()) {
        selectedFile_ = 0;
    } else {
        selectedFile_ = std::clamp(selected, 0, static_cast<int>(files_.size()) - 1);
    }
    fileHover_ = -1;
    fileRowRects_.clear();
    if (!files_.empty() && files_[static_cast<size_t>(selectedFile_)].loaded) {
        diff_ = files_[static_cast<size_t>(selectedFile_)].diff;
    } else {
        diff_ = DiffResult{};
    }
    added_ = diff_.added;
    removed_ = diff_.removed;
    updateLanguageForTitle(files_.empty() ? std::wstring{} : files_[static_cast<size_t>(selectedFile_)].title);
    fillPane(left_, false);
    fillPane(right_, true);
    layout(area_);
    if (window_) InvalidateRect(window_, nullptr, TRUE);
    if (!files_.empty() && !files_[static_cast<size_t>(selectedFile_)].loaded &&
        fileSelectHandler_) {
        fileSelectHandler_(selectedFile_);
    }
}

void DiffViewer::selectFile(int index) {
    if (index < 0 || index >= static_cast<int>(files_.size())) return;
    if (index == selectedFile_) return;
    selectedFile_ = index;
    updateLanguageForTitle(files_[static_cast<size_t>(index)].title);
    if (files_[static_cast<size_t>(index)].loaded) {
        diff_ = files_[static_cast<size_t>(index)].diff;
        added_ = diff_.added;
        removed_ = diff_.removed;
        fillPane(left_, false);
        fillPane(right_, true);
        if (window_) InvalidateRect(window_, nullptr, TRUE);
    } else {
        diff_ = DiffResult{};
        added_ = 0;
        removed_ = 0;
        fillPane(left_, false);
        fillPane(right_, true);
        if (window_) InvalidateRect(window_, nullptr, TRUE);
        if (fileSelectHandler_) fileSelectHandler_(index);
    }
}

int DiffViewer::fileListWidth() const {
    if (files_.empty()) return 0;
    const int total = std::max(0, static_cast<int>(area_.right - area_.left));
    const int defaultWidth = MulDiv(theme_.multiDiffFileListWidth, dpi_, 96);
    const int minWidth = MulDiv(theme_.multiDiffFileListMinWidth, dpi_, 96);
    const int minEditor = MulDiv(theme_.multiDiffMinEditorWidth, dpi_, 96);
    if (total < minWidth) return 0;
    // The diffs give way down to their minimum before the list does
    // (multiDiffEditorWithFileListWidget.ts:88-100).
    const int limit = total - std::min(minEditor, std::max(0, total - minWidth));
    return std::clamp(limit, minWidth, defaultWidth);
}

RECT DiffViewer::fileListRect() const {
    const RECT header = headerRect();
    return RECT{0, header.bottom, fileListWidth(), area_.bottom - area_.top};
}

void DiffViewer::paintFileList(HDC dc) {
    if (files_.empty()) return;
    const int listWidth = fileListWidth();
    if (listWidth <= 0) return;
    const RECT list = fileListRect();
    if (list.bottom <= list.top) return;

    HBRUSH background = CreateSolidBrush(RGB(theme_.editorBackground.r, theme_.editorBackground.g,
                                             theme_.editorBackground.b));
    FillRect(dc, &list, background);
    DeleteObject(background);
    RECT separator{list.right, list.top, list.right + MulDiv(1, dpi_, 96), list.bottom};
    HBRUSH separatorBrush = CreateSolidBrush(RGB(theme_.panelBorder.r, theme_.panelBorder.g,
                                                theme_.panelBorder.b));
    FillRect(dc, &separator, separatorBrush);
    DeleteObject(separatorBrush);

    const int rowHeight = MulDiv(theme_.listRowHeight, dpi_, 96);
    const int pad = MulDiv(theme_.multiDiffFileListPadding, dpi_, 96);
    const int iconSize = MulDiv(16, dpi_, 96);
    const int gap = MulDiv(6, dpi_, 96);
    HFONT font = CreateFontW(-MulDiv(theme_.uiFontSizePx, dpi_, 96), 0, 0, 0, FW_NORMAL, FALSE,
                             FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, uiFontFamily());
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    fileRowRects_.clear();
    int y = list.top;
    for (size_t i = 0; i < files_.size(); ++i) {
        if (y + rowHeight > list.bottom) break;
        RECT row{list.left, y, list.right, y + rowHeight};
        fileRowRects_.push_back(row);
        const DiffFileEntry &entry = files_[i];
        const bool selected = static_cast<int>(i) == selectedFile_;
        const bool hovered = static_cast<int>(i) == fileHover_ && !selected;
        if (selected) {
            HBRUSH brush = CreateSolidBrush(RGB(theme_.listActiveSelectionBackground.r,
                                                theme_.listActiveSelectionBackground.g,
                                                theme_.listActiveSelectionBackground.b));
            FillRect(dc, &row, brush);
            DeleteObject(brush);
        } else if (hovered) {
            HBRUSH brush = CreateSolidBrush(RGB(theme_.listHoverBackground.r,
                                                theme_.listHoverBackground.g,
                                                theme_.listHoverBackground.b));
            FillRect(dc, &row, brush);
            DeleteObject(brush);
        }
        RECT icon{row.left + pad, row.top + (rowHeight - iconSize) / 2, row.left + pad + iconSize,
                  row.top + (rowHeight + iconSize) / 2};
        const std::string iconName = entry.icon.empty() ? std::string("file") : entry.icon;
        if (iconName == "file") {
            drawCodiconGlyph(dc, assetDir_, 0xEA7Bu /* file */, 16, dpi_,
                             selected ? theme_.listActiveSelectionForeground : theme_.iconForeground,
                             icon);
        } else {
            drawAssetIcon(dc, assetDir_, iconName.c_str(), selected ? "active" : "normal", icon, 16,
                          dpi_);
        }
        const int labelLeft = icon.right + gap;
        const Rgba foreground = selected ? theme_.listActiveSelectionForeground
                                         : theme_.editorForeground;
        const wchar_t status = entry.status ? entry.status : L'M';
        Rgba statusColour = theme_.gitModified;
        switch (status) {
            case L'A': statusColour = theme_.gitAdded; break;
            case L'D': statusColour = theme_.gitDeleted; break;
            case L'R':
            case L'C': statusColour = theme_.gitRenamed; break;
            default: break;
        }
        if (selected) statusColour = theme_.listActiveSelectionForeground;
        RECT statusRect{row.right - pad - MulDiv(16, dpi_, 96), row.top, row.right - pad,
                        row.bottom};
        SetTextColor(dc, RGB(statusColour.r, statusColour.g, statusColour.b));
        DrawTextW(dc, &status, 1, &statusRect, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        const int textRight = statusRect.left - gap;
        if (labelLeft >= textRight) {
            y += rowHeight;
            continue;
        }
        SetTextColor(dc, RGB(foreground.r, foreground.g, foreground.b));
        const int available = textRight - labelLeft;
        SIZE nameSize{};
        if (!entry.title.empty()) {
            GetTextExtentPoint32W(dc, entry.title.c_str(), static_cast<int>(entry.title.size()),
                                  &nameSize);
        }
        RECT nameRect{labelLeft, row.top, textRight, row.bottom};
        DrawTextW(dc, entry.title.c_str(), static_cast<int>(entry.title.size()), &nameRect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (!entry.description.empty() && nameSize.cx + gap < available) {
            const Rgba descriptionColour =
                selected ? theme_.listActiveSelectionForeground : theme_.descriptionForeground;
            SetTextColor(dc, RGB(descriptionColour.r, descriptionColour.g, descriptionColour.b));
            RECT descriptionRect{labelLeft + nameSize.cx + gap, row.top, textRight, row.bottom};
            DrawTextW(dc, entry.description.c_str(), static_cast<int>(entry.description.size()),
                      &descriptionRect,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        y += rowHeight;
    }
    SelectObject(dc, oldFont);
    DeleteObject(font);
}

RECT DiffViewer::headerRect() const {
    // VS Code 1.104: single-file diff has no redundant inner title bar below
    // breadcrumbs; multi-file commit diffs keep the 35 px header above the list.
    const LONG width = area_.right - area_.left;
    if (files_.empty()) return RECT{0, 0, width, 0};
    RECT header{0, 0, width, area_.bottom - area_.top};
    header.bottom =
        std::min<LONG>(header.bottom, header.top + MulDiv(theme_.titleBarHeight, dpi_, 96));
    return header;
}

RECT DiffViewer::overviewRect() const {
    const RECT header = headerRect();
    const LONG totalW = area_.right - area_.left;
    const LONG totalH = area_.bottom - area_.top;
    const LONG rulerW = MulDiv(theme_.scrollbarWidth > 0 ? theme_.scrollbarWidth : 14, dpi_, 96);
    return RECT{std::max<LONG>(0, totalW - rulerW), header.bottom, totalW, totalH};
}

RECT DiffViewer::dividerRect() const {
    const RECT header = headerRect();
    const RECT overview = overviewRect();
    RECT body{0, header.bottom, overview.left, overview.bottom};
    const int listWidth = fileListWidth();
    if (listWidth > 0) body.left += listWidth + MulDiv(kPaneGap, dpi_, 96);
    const LONG gap = std::max<LONG>(1, MulDiv(kPaneGap, dpi_, 96));
    const LONG middle = body.left + (body.right - body.left) / 2;
    return RECT{middle - gap / 2, body.top, middle - gap / 2 + gap, body.bottom};
}

RECT DiffViewer::paneRect(int index) const {
    const RECT header = headerRect();
    const RECT overview = overviewRect();
    const RECT div = dividerRect();
    RECT body{0, header.bottom, overview.left, overview.bottom};
    const int listWidth = fileListWidth();
    if (listWidth > 0) body.left += listWidth + MulDiv(kPaneGap, dpi_, 96);
    if (index == 0) {
        body.right = std::max(body.left, div.left);
        return body;
    }
    body.left = std::min(body.right, div.right);
    return body;
}

void DiffViewer::layout(const RECT &area) {
    area_ = area;
    if (!window_) return;
    MoveWindow(window_, area.left, area.top, area.right - area.left, area.bottom - area.top,
               TRUE);
    const RECT leftRect = paneRect(0);
    const RECT rightRect = paneRect(1);
    if (left_.editor) {
        MoveWindow(left_.editor, leftRect.left, leftRect.top, leftRect.right - leftRect.left,
                   leftRect.bottom - leftRect.top, TRUE);
        InvalidateRect(left_.editor, nullptr, TRUE);
    }
    if (right_.editor) {
        MoveWindow(right_.editor, rightRect.left, rightRect.top, rightRect.right - rightRect.left,
                   rightRect.bottom - rightRect.top, TRUE);
        InvalidateRect(right_.editor, nullptr, TRUE);
    }
    InvalidateRect(window_, nullptr, TRUE);
}

void DiffViewer::show() {
    if (window_) ShowWindow(window_, SW_SHOW);
}

void DiffViewer::hide() {
    if (window_) ShowWindow(window_, SW_HIDE);
}

bool DiffViewer::visible() const {
    return window_ && IsWindowVisible(window_);
}

void DiffViewer::syncScrollFrom(HWND source) {
    if (syncing_) return;
    HWND target = source == left_.editor ? right_.editor : left_.editor;
    if (!source || !target) return;
    syncing_ = true;
    const long long line = SendMessageW(source, SCI_GETFIRSTVISIBLELINE, 0, 0);
    SendMessageW(target, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(line), 0);
    const long long xOffset = SendMessageW(source, SCI_GETXOFFSET, 0, 0);
    SendMessageW(target, SCI_SETXOFFSET, static_cast<WPARAM>(xOffset), 0);
    syncing_ = false;
    if (window_) {
        const RECT ruler = overviewRect();
        InvalidateRect(window_, &ruler, FALSE);
    }
}

void DiffViewer::scrollToOverviewY(int y) {
    if (!right_.editor) return;
    const RECT ruler = overviewRect();
    const int height = std::max(1, static_cast<int>(ruler.bottom - ruler.top));
    const int total = std::max(1, static_cast<int>(SendMessageW(right_.editor, SCI_GETLINECOUNT, 0, 0)));
    const int visible = std::max(1, static_cast<int>(SendMessageW(right_.editor, SCI_LINESONSCREEN, 0, 0)));
    if (total <= visible) return;
    const int sliderH = std::max(MulDiv(theme_.scrollbarMinSliderSize > 0 ? theme_.scrollbarMinSliderSize : 20, dpi_, 96),
                                 MulDiv(height, visible, total));
    const int track = std::max(1, height - sliderH);
    const int targetTop = std::clamp(y - dragOverviewOffsetY_ - static_cast<int>(ruler.top), 0, track);
    const int maxFirst = std::max(0, total - visible);
    const int firstLine = MulDiv(targetTop, maxFirst, track);
    SendMessageW(right_.editor, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(firstLine), 0);
    syncScrollFrom(right_.editor);
}

void DiffViewer::paintOverviewRuler(HDC dc) {
    const RECT ruler = overviewRect();
    const int height = static_cast<int>(ruler.bottom - ruler.top);
    const int width = static_cast<int>(ruler.right - ruler.left);
    if (width <= 0 || height <= 0) return;

    HBRUSH bgBrush = CreateSolidBrush(theme_.editorBackground.colorref());
    FillRect(dc, &ruler, bgBrush);
    DeleteObject(bgBrush);

    // 1 px subtle left border matching VS Code's diff overview ruler.
    const int edgeW = std::max(1, MulDiv(1, dpi_, 96));
    RECT edge{ruler.left, ruler.top, ruler.left + edgeW, ruler.bottom};
    HBRUSH edgeBrush = CreateSolidBrush(theme_.border.colorref());
    FillRect(dc, &edge, edgeBrush);
    DeleteObject(edgeBrush);

    // Red/green diff ticks proportional to total row count.
    const size_t rows = diff_.rows.size();
    if (rows > 0) {
        HBRUSH addBrush = CreateSolidBrush(theme_.gitAdded.colorref());
        HBRUSH delBrush = CreateSolidBrush(theme_.gitDeleted.colorref());
        const int half = std::max(2, width / 2);
        const int minTick = std::max(2, MulDiv(2, dpi_, 96));
        for (size_t i = 0; i < rows; ++i) {
            const DiffRow::Kind kind = diff_.rows[i].kind;
            if (kind == DiffRow::Kind::Equal) continue;
            const int yTop = ruler.top + static_cast<int>(i * static_cast<size_t>(height) / rows);
            const int yBot = std::min<int>(ruler.bottom, yTop + minTick);
            if (kind == DiffRow::Kind::Removed || kind == DiffRow::Kind::Changed) {
                RECT tick{ruler.left + edgeW, yTop, ruler.left + half, yBot};
                FillRect(dc, &tick, delBrush);
            }
            if (kind == DiffRow::Kind::Added || kind == DiffRow::Kind::Changed) {
                RECT tick{ruler.left + half, yTop, ruler.right, yBot};
                FillRect(dc, &tick, addBrush);
            }
        }
        DeleteObject(addBrush);
        DeleteObject(delBrush);
    }

    // Translucent theme scrollbar slider.
    if (right_.editor) {
        const int total = std::max(1, static_cast<int>(SendMessageW(right_.editor, SCI_GETLINECOUNT, 0, 0)));
        const int visible = std::max(1, static_cast<int>(SendMessageW(right_.editor, SCI_LINESONSCREEN, 0, 0)));
        if (total > visible) {
            const int first = std::max(0, static_cast<int>(SendMessageW(right_.editor, SCI_GETFIRSTVISIBLELINE, 0, 0)));
            const int maxFirst = std::max(1, total - visible);
            const int minH = MulDiv(theme_.scrollbarMinSliderSize > 0 ? theme_.scrollbarMinSliderSize : 20, dpi_, 96);
            const int sliderH = std::clamp(MulDiv(height, visible, total), minH, height);
            const int sliderY = ruler.top + MulDiv(height - sliderH, std::min(first, maxFirst), maxFirst);
            const Rgba &sliderRgba = draggingOverview_ ? theme_.scrollbarSliderActive
                                   : hoverOverview_    ? theme_.scrollbarSliderHover
                                                       : theme_.scrollbarSlider;
            const Rgba blended = blendOver(sliderRgba, theme_.editorBackground);
            RECT thumb{ruler.left + edgeW, sliderY, ruler.right, sliderY + sliderH};
            HBRUSH thumbBrush = CreateSolidBrush(blended.colorref());
            FillRect(dc, &thumb, thumbBrush);
            DeleteObject(thumbBrush);
        }
    }
}

void DiffViewer::paintHeader(HDC dc) {
    const RECT header = headerRect();
    if (header.bottom <= header.top) {
        closeRect_ = RECT{};
        return;
    }
    HBRUSH background = CreateSolidBrush(RGB(theme_.tabActiveBackground.r,
                                             theme_.tabActiveBackground.g,
                                             theme_.tabActiveBackground.b));
    FillRect(dc, &header, background);
    DeleteObject(background);
    RECT bottomBorder{header.left, header.bottom - std::max(1, MulDiv(1, dpi_, 96)),
                      header.right, header.bottom};
    HBRUSH borderBrush = CreateSolidBrush(theme_.panelBorder.colorref());
    FillRect(dc, &bottomBorder, borderBrush);
    DeleteObject(borderBrush);

    const int pad = MulDiv(8, dpi_, 96);
    const int fontHeight = MulDiv(theme_.uiFontSizePx, dpi_, 96);

    HFONT font = CreateFontW(-fontHeight, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, uiFontFamily());
    HGDIOBJ previous = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);

    // Close button: the same codicon the tab strip uses.
    const int button = MulDiv(22, dpi_, 96);
    closeRect_ = RECT{header.right - pad - button, header.top + (header.bottom - header.top - button) / 2,
                      header.right - pad, header.top + (header.bottom - header.top - button) / 2 + button};
    const int maxTextRight = std::max<int>(header.left + pad, closeRect_.left - pad);

    int x = header.left + pad;
    SetTextColor(dc, RGB(theme_.tabActiveForeground.r, theme_.tabActiveForeground.g,
                         theme_.tabActiveForeground.b));
    const std::wstring title = title_.empty() ? std::wstring(L"Diff") : title_;
    SIZE titleSize{};
    GetTextExtentPoint32W(dc, title.c_str(), static_cast<int>(title.size()), &titleSize);
    RECT titleRect{x, header.top, maxTextRight, header.bottom};
    DrawTextW(dc, title.c_str(), static_cast<int>(title.size()), &titleRect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    x += titleSize.cx + pad * 2;

    // "+N −M" summary, clipped so it never paints over the close button.
    if (x < maxTextRight) {
        wchar_t summary[64]{};
        swprintf_s(summary, L"+%d  \u2212%d", added_, removed_);
        SetTextColor(dc, RGB(theme_.descriptionForeground.r, theme_.descriptionForeground.g,
                             theme_.descriptionForeground.b));
        SIZE summarySize{};
        GetTextExtentPoint32W(dc, summary, static_cast<int>(wcslen(summary)), &summarySize);
        RECT summaryRect{x, header.top, maxTextRight, header.bottom};
        DrawTextW(dc, summary, static_cast<int>(wcslen(summary)), &summaryRect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        x += summarySize.cx + pad * 2;
    }
    if (!subtitle_.empty() && x < maxTextRight) {
        RECT subRect{x, header.top, maxTextRight, header.bottom};
        DrawTextW(dc, subtitle_.c_str(), static_cast<int>(subtitle_.size()), &subRect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    SelectObject(dc, previous);
    DeleteObject(font);
    drawCodiconGlyph(dc, assetDir_, 0xEA76u /* close */, 16, dpi_,
                     hoverClose_ ? theme_.foreground : theme_.iconForeground, closeRect_);
}

LRESULT CALLBACK DiffViewer::windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto *self = reinterpret_cast<DiffViewer *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) {
        // Create() stores `this` in GWLP_USERDATA *after* CreateWindowExW returns, so
        // the messages that arrive during creation (WM_CREATE, WM_SIZE, the first
        // WM_PAINT) must go to the default procedure instead of dereferencing null.
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    return self->handle(msg, wParam, lParam);
}

LRESULT CALLBACK DiffViewer::paneProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                      UINT_PTR, DWORD_PTR ref) {
    auto *self = reinterpret_cast<DiffViewer *>(ref);
    switch (msg) {
        case WM_MOUSEWHEEL:
        case WM_VSCROLL:
        case WM_HSCROLL:
        case WM_KEYDOWN: {
            // Let Scintilla scroll first, then copy the position to the other pane.
            const LRESULT result = DefSubclassProc(hwnd, msg, wParam, lParam);
            if (self) self->syncScrollFrom(hwnd);
            return result;
        }
        default:
            break;
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

LRESULT DiffViewer::handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(window_, &ps);
            if (dc) {
                RECT client{};
                GetClientRect(window_, &client);
                HBRUSH background = CreateSolidBrush(RGB(theme_.editorBackground.r,
                                                         theme_.editorBackground.g,
                                                         theme_.editorBackground.b));
                FillRect(dc, &client, background);
                DeleteObject(background);
                paintHeader(dc);
                paintFileList(dc);
                const RECT div = dividerRect();
                HBRUSH divBrush = CreateSolidBrush(theme_.border.colorref());
                FillRect(dc, &div, divBrush);
                DeleteObject(divBrush);
                paintOverviewRuler(dc);
                EndPaint(window_, &ps);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (draggingOverview_) {
                scrollToOverviewY(point.y);
                return 0;
            }
            const RECT ruler = overviewRect();
            const bool overRuler = PtInRect(&ruler, point) != 0;
            const bool over = point.x >= closeRect_.left && point.x < closeRect_.right &&
                              point.y >= closeRect_.top && point.y < closeRect_.bottom;
            int fileHover = -1;
            for (size_t i = 0; i < fileRowRects_.size(); ++i) {
                if (point.x >= fileRowRects_[i].left && point.x < fileRowRects_[i].right &&
                    point.y >= fileRowRects_[i].top && point.y < fileRowRects_[i].bottom) {
                    fileHover = static_cast<int>(i);
                    break;
                }
            }
            if (over != hoverClose_ || fileHover != fileHover_ || overRuler != hoverOverview_) {
                hoverClose_ = over;
                fileHover_ = fileHover;
                hoverOverview_ = overRuler;
                InvalidateRect(window_, nullptr, FALSE);
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window_, 0};
                TrackMouseEvent(&track);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (hoverClose_ || fileHover_ != -1 || hoverOverview_) {
                hoverClose_ = false;
                fileHover_ = -1;
                hoverOverview_ = false;
                InvalidateRect(window_, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const RECT ruler = overviewRect();
            if (PtInRect(&ruler, point) && right_.editor) {
                draggingOverview_ = true;
                SetCapture(window_);
                const int height = std::max(1, static_cast<int>(ruler.bottom - ruler.top));
                const int total = std::max(1, static_cast<int>(SendMessageW(right_.editor, SCI_GETLINECOUNT, 0, 0)));
                const int visible = std::max(1, static_cast<int>(SendMessageW(right_.editor, SCI_LINESONSCREEN, 0, 0)));
                const int first = std::max(0, static_cast<int>(SendMessageW(right_.editor, SCI_GETFIRSTVISIBLELINE, 0, 0)));
                const int maxFirst = std::max(1, total - visible);
                const int minH = MulDiv(theme_.scrollbarMinSliderSize > 0 ? theme_.scrollbarMinSliderSize : 20, dpi_, 96);
                const int sliderH = std::clamp(MulDiv(height, visible, total), minH, height);
                const int sliderY = ruler.top + MulDiv(height - sliderH, std::min(first, maxFirst), maxFirst);
                if (point.y >= sliderY && point.y <= sliderY + sliderH) {
                    dragOverviewOffsetY_ = point.y - sliderY;
                } else {
                    dragOverviewOffsetY_ = sliderH / 2;
                    scrollToOverviewY(point.y);
                }
                InvalidateRect(window_, &ruler, FALSE);
                return 0;
            }
            if (point.x >= closeRect_.left && point.x < closeRect_.right &&
                point.y >= closeRect_.top && point.y < closeRect_.bottom) {
                if (closeHandler_) closeHandler_();
                return 0;
            }
            for (size_t i = 0; i < fileRowRects_.size(); ++i) {
                if (point.x >= fileRowRects_[i].left && point.x < fileRowRects_[i].right &&
                    point.y >= fileRowRects_[i].top && point.y < fileRowRects_[i].bottom) {
                    selectFile(static_cast<int>(i));
                    return 0;
                }
            }
            return 0;
        }
        case WM_LBUTTONUP:
            if (draggingOverview_) {
                draggingOverview_ = false;
                ReleaseCapture();
                const RECT ruler = overviewRect();
                InvalidateRect(window_, &ruler, FALSE);
            }
            return 0;
        case WM_CAPTURECHANGED:
            draggingOverview_ = false;
            return 0;
        case WM_CTLCOLOREDIT: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, RGB(theme_.editorForeground.r, theme_.editorForeground.g,
                                 theme_.editorForeground.b));
            SetBkColor(dc, RGB(theme_.editorBackground.r, theme_.editorBackground.g,
                               theme_.editorBackground.b));
            if (!editBrush_) {
                editBrush_ = CreateSolidBrush(RGB(theme_.editorBackground.r,
                                                  theme_.editorBackground.g,
                                                  theme_.editorBackground.b));
            }
            return reinterpret_cast<LRESULT>(editBrush_);
        }
        case WM_SIZE:
            layout(area_);
            return 0;
        case WM_DESTROY:
            window_ = nullptr;
            return 0;
        default:
            break;
    }
    return DefWindowProcW(window_, msg, wParam, lParam);
}

}  // namespace nc
