// NightCode - side-by-side diff editor.
//
// VS Code's diff editor is two text models in one editor widget: the original on
// the left, the modified text on the right, aligned row by row, with a line
// background for inserted/removed lines and one shared scroll position. NightCode
// has no document model to decorate, so it hosts two read-only Scintilla panes and
// feeds each one a *display text* built from the diff rows: every row contributes
// exactly one line to each side (an empty line where that side has nothing), which
// makes the panes 1:1 and lets the scroll position be copied straight across.
//
// The line backgrounds use `diffEditor.insertedLineBackground` /
// `removedLineBackground` from the theme. Intra-line (word level) highlighting is
// not drawn yet; see docs/status.md.
#pragma once

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

#include "diff.hpp"
#include "languages.hpp"
#include "theme.hpp"

namespace nc {

// One file of a multi-file diff (a commit's "Open Changes" page). The list on
// the left mirrors VS Code's multi-diff editor file list: file icon, name,
// dimmed directory and the A/D/M/R status letter.
struct DiffFileEntry {
    std::wstring title;
    std::wstring description;
    std::string icon;
    wchar_t status = L'M';
    bool loaded = true;
    DiffResult diff;
};

class DiffViewer {
public:
    DiffViewer() = default;
    ~DiffViewer();

    bool create(HWND parent, const std::wstring &assetDir);
    void setTheme(const Theme &theme);
    void setDpi(int dpi);
    void setUseDirectWrite(bool enabled) { useDirectWrite_ = enabled; }
    void setCloseHandler(std::function<void()> handler);
    // Called when the user selects a file entry whose diff has not been loaded yet.
    void setFileSelectHandler(std::function<void(int)> handler);
    // Populates a lazily loaded file entry's diff and refreshes the panes if selected.
    void setFileDiff(int index, DiffResult diff);

    // Fills the viewer with one diff. `title` is the file name shown in the header,
    // and `subtitle` the two sides' labels ("HEAD" and "Working Tree", say).
    void open(const std::wstring &title, const std::wstring &subtitle, const DiffResult &diff);
    // A commit's changes: a 260 px file list on the left and the selected file's
    // diff on the right (multiDiffEditorWithFileListWidget.ts).
    void openFiles(const std::wstring &title, const std::wstring &subtitle,
                   std::vector<DiffFileEntry> files, int selected = 0);

    void layout(const RECT &area);
    void show();
    void hide();
    bool visible() const;

    HWND hwnd() const { return window_; }

    // State for the automated checks (no pixels involved).
    int addedLines() const { return added_; }
    int removedLines() const { return removed_; }
    int rowCount() const { return static_cast<int>(diff_.rows.size()); }
    bool approximate() const { return diff_.approximate; }
    const std::wstring &title() const { return title_; }
    int fileCount() const { return static_cast<int>(files_.size()); }
    int selectedFile() const { return selectedFile_; }
    bool multiFile() const { return !files_.empty(); }

private:
    bool useDirectWrite_ = false;
    struct Pane {
        HWND editor = nullptr;
        std::wstring label;
    };

    static LRESULT CALLBACK windowProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK paneProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT handle(UINT msg, WPARAM wParam, LPARAM lParam);

    void createPane(Pane &pane);
    void applyPaneConfig(Pane &pane, bool modified);
    void fillPane(Pane &pane, bool modified);
    void paintHeader(HDC dc);
    void paintFileList(HDC dc);
    void paintOverviewRuler(HDC dc);
    void selectFile(int index);
    int fileListWidth() const;
    RECT fileListRect() const;
    RECT dividerRect() const;
    RECT overviewRect() const;
    void scrollToOverviewY(int y);
    void syncScrollFrom(HWND source);
    void updateLanguageForTitle(const std::wstring &fileName);
    RECT headerRect() const;
    RECT paneRect(int index) const;

    HWND parent_ = nullptr;
    HWND window_ = nullptr;
    std::wstring assetDir_;
    std::wstring title_;
    std::wstring subtitle_;

    Pane left_;
    Pane right_;

    DiffResult diff_;
    int added_ = 0;
    int removed_ = 0;

    std::vector<DiffFileEntry> files_;
    int selectedFile_ = 0;
    int fileHover_ = -1;
    std::vector<RECT> fileRowRects_;

    LanguageId language_ = LanguageId::PlainText;
    Theme theme_{};
    int dpi_ = 96;
    RECT area_{};
    bool syncing_ = false;
    bool hoverOverview_ = false;
    bool draggingOverview_ = false;
    int dragOverviewOffsetY_ = 0;
    std::function<void()> closeHandler_;
    std::function<void(int)> fileSelectHandler_;
    bool hoverClose_ = false;
    RECT closeRect_{};
    HBRUSH editBrush_ = nullptr;
};

}  // namespace nc
