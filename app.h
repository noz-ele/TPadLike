#pragma once

#include "document.h"
#include "ini.h"
#include "resource.h"
#include <algorithm>
#include <initializer_list>
#include <shellapi.h>

enum Command : UINT {
    New = 1000, Open, Save, SaveAs, SaveFormat, Reload, ReloadUtf8, ReloadBom, Reload932, Close,
    SaveClose, ReadOnly, Undo, Redo, Cut, Copy, Paste, PasteBlock, Delete, SelectAll, SelectRectangle,
    CopyLine, CutLine, DeleteLine, DuplicateLine, Indent, Unindent, SpaceIndent, SpaceUnindent,
    Upper, Lower, FullWidth, HalfWidth,
    Search, Replace, Next, Prior, GoLine, MatchBracket, ToggleRuler, ToggleNumbers, ToggleSpaces,
    ToggleFullSpaces, ToggleTabs, ToggleEol, ToggleEof, ToggleCurrent, ToggleIndent, Font, Tab4, Tab8,
    Light, Dark, Blue, Topmost, OpenUrl, Tag, About, FileSize, LineNumberFont, RulerFont, ReloadUtf16,
    ChooseLanguage, DefaultLanguage, ZoomIn, ZoomOut, ZoomReset, ZoomSettings, Options, ToggleWrap, Wrap80, Wrap100, Wrap120, WrapCustom,
    ToggleWindowWrap, RecentFirst = 1200
};

enum class WrapMode { Off, Columns, Window };

// How the file at App::path compares with what the document last read from it or wrote to it.
enum class Disk { Same, Changed, Missing };

struct Point { pad::Pos row = 0, col = 0; };

struct Block {
    bool active = false;
    Point anchor, caret;
    pad::Pos top() const { return (std::min)(anchor.row, caret.row); }
    pad::Pos bottom() const { return (std::max)(anchor.row, caret.row); }
    pad::Pos left() const { return (std::min)(anchor.col, caret.col); }
    pad::Pos right() const { return (std::max)(anchor.col, caret.col); }
};

struct WrapBreak {
    pad::Pos start, displayRow;
    uint64_t column;
};

struct DisplayLine {
    pad::Pos row, start, end;
    uint64_t column;
    bool last;
};

struct Format {
    pad::Encoding encoding;
    pad::Newline newline;
};

struct EditorFont {
    const wchar_t* section;
    LOGFONTW spec{};
    HFONT handle = nullptr;
    int width = 8, height = 16;
};

// What a unit of text is to the profile's syntax rules. Comment, String and Keyword index App::syntax,
// less one. Strong is plain text drawn bold.
enum class Kind : uint8_t { Plain, Comment, String, Keyword, Strong };

// The per-extension settings of the open file: [Profiles] in the settings file names a profile file and a
// section in it. The view settings it holds are applied to App directly; this keeps the syntax rules.
struct Profile {
    std::wstring id;  // empty when the file has no profile
    // A comment or string that may run over several rows; open and close are never empty.
    struct Block { std::wstring open, close; Kind kind; };
    static constexpr size_t maxBlocks = 16;
    std::vector<Block> blocks;
    std::vector<std::wstring> lineComments;
    std::wstring quotes;
    std::wstring heading;     // a row beginning with this is a keyword throughout
    std::wstring blockquote;  // a row beginning with this is a comment throughout
    std::vector<std::wstring> strong;  // text between two of the same of these on a row is bold
    std::wstring wordChars;   // units that belong to words besides the built-in ones
    std::vector<std::wstring> keywords;  // sorted; lower case when keywordCase is false
    std::vector<std::wstring> embed;     // lower case names of the tags whose content is code
    std::wstring colors[3];  // hex text for Comment, String, Keyword; empty keeps the theme's colour
    wchar_t escape = 0;
    // tags: outside the content of the embed tags only the inside of <...> is coloured, the tag name as a keyword.
    bool keywordBold = false, keywordCase = true, tags = false;
    bool multiline() const { return !blocks.empty() || tags; }
    bool colored() const {
        return multiline() || !lineComments.empty() || !quotes.empty() || !keywords.empty() || !heading.empty() ||
            !blockquote.empty() || !strong.empty();
    }
};

// What a row begins in, carried over from the rows before it: code, the inside of a tag, or the inside of
// block number n (syntaxBlock + n). syntaxEmbedded is added while inside the content of an embed tag, or
// inside the tag that opens it.
using SyntaxState = uint8_t;
constexpr SyntaxState syntaxCode = 0, syntaxTag = 1, syntaxBlock = 2, syntaxEmbedded = 0x80;

class Language {
public:
    bool load(const std::wstring& path);
    bool isDefault() const { return strings_.empty(); }
    const wchar_t* text(pad::View key, const wchar_t* fallback) const;
    std::wstring format(pad::View key, const wchar_t* fallback, std::initializer_list<pad::View> values) const;

private:
    std::vector<pad::Ini::Entry> strings_;
};

struct App {
    static constexpr int normalZoom = 100, minZoom = 50, maxZoom = 300, zoomStep = 10;
    static constexpr unsigned defaultWrapColumns = 100, minWrapColumns = 8, maxWrapColumns = 1000;

    HINSTANCE instance = nullptr;
    HWND main = nullptr, status = nullptr, search = nullptr;
    HMENU recentMenu = nullptr;
    EditorFont textFont{L"TextFont"}, lineNumberFont{L"LineNumberFont"}, rulerFont{L"RulerFont"};
    HBITMAP backing = nullptr;
    HDC backDC = nullptr;
    HGDIOBJ backOriginal = nullptr;
    HBRUSH brushes[8]{};
    RECT area{};
    int backingWidth = 0, backingHeight = 0;
    int dpi = 96, cell = 8, lineHeight = 20, textTop = 2, gutter = 0, rulerHeight = 0, inset = 0, statusHeight = 0;
    int caretWidth = 0, caretHeight = 0, rulerHeadingWidth = 16;
    int wheel = 0, zoomWheel = 0;
    int zoom = normalZoom, defaultZoom = normalZoom;
    unsigned tab = 4, wrapColumns = defaultWrapColumns;
    WrapMode wrapMode = WrapMode::Off;
    int theme = 0;
    COLORREF colors[8]{};
    COLORREF syntax[3]{};
    HFONT boldFont = nullptr;
    Profile profile;
    // The state row syntaxRow begins in at text version syntaxVersion, kept so that painting the next
    // screen does not look back over the rows before it again.
    uint64_t syntaxVersion = UINT64_MAX;
    pad::Pos syntaxRow = 0;
    SyntaxState syntaxState = syntaxCode;
    UINT blockClipboard = 0;
    bool hasCaret = false, caretShown = false, composing = false, dragging = false, draggingLines = false;
    bool numbers = true, ruler = true, spaces = false, fullSpaces = false, tabs = true, eol = true, eof = true;
    bool current = true, autoIndent = false, readOnly = false, topmost = false, matchCase = false;
    // The text font draws nothing for the underscore, or for the overline, at its present size, so the
    // editor draws the line itself.
    bool lostUnderscore = false, lostOverline = false;
    wchar_t pendingHigh = 0;
    std::wstring composition, query, replacement, statusNote;
    std::wstring path, exe, ini, languageFile;
    Disk disk = Disk::Same;
    // watch is signalled when something in the folder of path changes; watchWait then posts a message to main.
    HANDLE watch = INVALID_HANDLE_VALUE, watchWait = nullptr;
    Language language;
    bool searchReplacing = false, searchReverse = false, searchEscapes = true;
    // sizing: the user is dragging the window frame. slowWrap: the last full wrap index took long enough to stutter.
    // mixedWrap: only the rows in view were wrapped at the current width; the rest of the index is at an older one.
    bool sizing = false, slowWrap = false, mixedWrap = false;
    // The text offset shown at the top of the view when the frame drag began.
    pad::Pos sizingTop = pad::absent;
    pad::Document doc;
    pad::Pos caret = 0, anchor = 0, scrollX = 0, scrollY = 0, widest = 0, desired = pad::absent;
    Block block;
    std::vector<WrapBreak> wrapBreaks;
    uint64_t wrapVersion = UINT64_MAX;
    unsigned indexedWrapColumns = 0, indexedTab = 0;
    pad::Pos trailingWrap = pad::absent;

    int px(int value) const { return MulDiv(value, dpi, 96); }
    int textLineHeight() const { return std::max(3, textFont.height); }
    int origin() const { return gutter + inset; }
    int pageRows() const { return std::max(1, (int(area.bottom) - rulerHeight) / lineHeight); }
    int pageCols() const { return std::max(1, (int(area.right) - origin()) / cell); }
    bool selected() const { return caret != anchor; }
    pad::Pos lo() const { return (std::min)(caret, anchor); }
    pad::Pos hi() const { return (std::max)(caret, anchor); }
    Point position(pad::Pos p) const;
    pad::Pos offset(Point point) const;
    Point hit(POINT point) const;
    pad::Pos displayRows() const { return doc.rows() + static_cast<pad::Pos>(wrapBreaks.size()); }
    void updateWrap();
    DisplayLine displayLine(pad::Pos row) const;
    Point displayPosition(pad::Pos at, bool trailing = false) const;
    Point activeDisplayPosition() const;
    pad::Pos displayOffset(Point point) const;
    pad::Pos placeOnDisplay(Point point);
    bool mutableText();
    void resetView();
    void resize();
    void setFonts();
    void setZoom(int percent);
    void createCaret();
    void setTheme();
    void setSyntaxColors();
    void layout();
    void refresh(bool visible = true);
    void refreshTitle();
    void syncCaret();
    void paint();
    void destroyGraphics();
    void scroll(bool horizontal, int command, int count = 1);
    void updateIme(LPARAM flags);
    void key(UINT key);
    void type(pad::View text);
    void drag(POINT point, bool initial);
    void selectWord(pad::Pos at);
    void remove(bool before, bool word = false);
    void insert(std::wstring text);
    void replaceRange(pad::Pos at, pad::Pos count, std::wstring text, bool highlight = false);
    void copy(bool cut, bool wholeLine = false);
    void paste(bool rectangle);
    void editBlock(pad::View text, bool deleting = false, bool backspace = false);
    std::wstring editNote(uint64_t version, pad::Pos repaired) const;
    void transform(UINT command);
    void jump(pad::Pos row);
    void matchBracket();
    void find(bool reverse, bool replaceOne, bool replaceAll);

    void initialize();
    void readSettings();
    // Applies the profile of path's extension over [Editor]. Returns a message when the profile cannot be read.
    std::wstring applyProfile();
    void setting(const wchar_t* key, int value);
    void showOptions(bool openZoom);
    void chooseFont(EditorFont& font);
    void chooseLanguage();
    void changeLanguage(const std::wstring& name);
    void localize();
    void menu();
    void menuState(HMENU popup);
    void context(POINT point);
    void command(UINT command);
    void note(std::wstring message);
    void alert(const wchar_t* message);
    bool confirm();
    bool save(bool as = false, const Format* format = nullptr);
    bool open(const std::wstring& name, pad::Encoding encoding = pad::Encoding::Auto, bool check = true);
    // Reads path again without asking about unsaved edits, keeping the caret's row and the scroll position.
    bool reload(pad::Encoding encoding = pad::Encoding::Auto);
    // Watches the folder of path, in place of the folder watched before, and takes the file as unchanged.
    void follow();
    void unfollow();
    // Waits for the next change in the watched folder.
    void awaitChange();
    // Compares the file at path with the document's stamp, and shows a difference in the title and the status bar.
    void checkDisk();
    std::wstring choosePath(bool save);
    void spawn(const std::wstring& path = L"");
    void drop(HDROP handle);
    std::vector<std::wstring> recent();
    void addRecent(const std::wstring& path);
    void showSearch(bool replace);
    void localizeSearch();
    void openUrl();
    void tagJump();
};

extern App app;
INT_PTR CALLBACK searchDialog(HWND, UINT, WPARAM, LPARAM);
std::wstring systemMessage(DWORD code);
std::wstring openError(const pad::Failure& failure);
std::wstring saveError(const pad::Failure& failure, pad::Encoding encoding);
