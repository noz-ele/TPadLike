#include "app.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dlgs.h>
#include <imm.h>
#include <prsht.h>
#include <windowsx.h>
#include <cwctype>
#include <exception>
#include <new>
#include <optional>
#include <stdexcept>
#include <utility>

using namespace pad;

App app;

namespace {

constexpr wchar_t windowClass[] = L"TPadLike.Editor";
constexpr wchar_t prefs[] = L"Editor";
constexpr wchar_t profilesGroup[] = L"Profiles";
constexpr wchar_t languageSetting[] = L"LanguageFile";
constexpr wchar_t defaultZoomSetting[] = L"DefaultZoom";
constexpr wchar_t wrapColumnsSetting[] = L"WrapColumns";
constexpr wchar_t wrapModeSetting[] = L"WrapMode";
constexpr unsigned wrapPresets[] = {80, 100, 120};
constexpr wchar_t englishIni[] = L"Language_en.ini";
constexpr UINT dragTimer = 1;
// watchTimer runs out a short while after the watched folder changed, so that a burst of changes is examined once.
constexpr UINT watchTimer = 2;
constexpr UINT watchDelay = 300;
// Posted by a thread pool thread when the watch whose handle is the WPARAM was signalled.
constexpr UINT folderChanged = WM_APP + 1;
constexpr unsigned recentCount = 10;

std::wstring field(HWND dialog, int id) {
    const HWND control = GetDlgItem(dialog, id);
    const int length = GetWindowTextLengthW(control);
    std::wstring out(length + 1, L'\0');
    out.resize(GetWindowTextW(control, out.data(), length + 1));
    return out;
}

void item(HMENU menu, UINT id, const wchar_t* title) { AppendMenuW(menu, MF_STRING, id, title); }
void separator(HMENU menu) { AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); }

void appendFilter(std::wstring& filter, const wchar_t* label, const wchar_t* pattern) {
    filter.append(label).push_back(L'\0');
    filter.append(pattern).push_back(L'\0');
}

HMENU submenu(HMENU menu, const wchar_t* title) {
    HMENU popup = CreatePopupMenu();
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(popup), title);
    return popup;
}

std::wstring escapeMenu(View text) {
    std::wstring out;
    for (wchar_t c : text) {
        if (c == L'&') out += c;
        out += c == L'\t' ? L' ' : c;
    }
    return out;
}

std::wstring folder(View path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == View::npos ? L"" : std::wstring(path.substr(0, slash + 1));
}

std::wstring absolute(const std::wstring& name) {
    DWORD size = GetFullPathNameW(name.c_str(), 0, nullptr, nullptr);
    if (!size || size > 32768) return name;
    std::wstring result(size, L'\0');
    const DWORD length = GetFullPathNameW(name.c_str(), size, result.data(), nullptr);
    if (!length || length >= size) return name;
    result.resize(length);
    return result;
}

std::wstring quote(View text) {
    std::wstring out(1, L'"');
    size_t slashes = 0;
    for (wchar_t c : text) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        out += c;
        slashes = 0;
    }
    out.append(slashes * 2, L'\\');
    out += L'"';
    return out;
}

INT_PTR CALLBACK lineDialog(HWND hwnd, UINT msg, WPARAM w, LPARAM) {
    if (msg == WM_INITDIALOG) {
        SetWindowTextW(hwnd, app.language.text(L"GoToLineTitle", L"指定行へ移動"));
        SetDlgItemTextW(hwnd, IDC_VALUE_LABEL, app.language.text(L"GoToLineLabel", L"行番号(&L)"));
        SetDlgItemTextW(hwnd, IDOK, app.language.text(L"GoToLineButton", L"移動"));
        SetDlgItemTextW(hwnd, IDCANCEL, app.language.text(L"CancelButton", L"キャンセル"));
        SetDlgItemInt(hwnd, IDC_VALUE, app.doc.rowAt(app.caret) + 1, FALSE);
        SendDlgItemMessageW(hwnd, IDC_VALUE, EM_SETSEL, 0, -1);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(w) == IDOK) {
        BOOL valid;
        const UINT row = GetDlgItemInt(hwnd, IDC_VALUE, &valid, FALSE);
        if (!valid || !row || row > app.doc.rows()) { MessageBeep(MB_ICONWARNING); return TRUE; }
        EndDialog(hwnd, row);
        return TRUE;
    }
    if (LOWORD(w) == IDCANCEL) { EndDialog(hwnd, 0); return TRUE; }
    return FALSE;
}

UINT readWrapColumns(HWND hwnd, int id) {
    wchar_t input[6];
    const int length = GetDlgItemTextW(hwnd, id, input, _countof(input));
    const bool digits = length > 0 && length <= 4 &&
        std::all_of(input, input + length, [](wchar_t c) { return c >= L'0' && c <= L'9'; });
    const UINT columns = digits ? GetDlgItemInt(hwnd, id, nullptr, FALSE) : 0;
    if (columns >= App::minWrapColumns && columns <= App::maxWrapColumns) return columns;
    const auto message = app.language.format(L"InvalidWrapColumns", L"折り返し桁数は{1}～{2}の整数で指定してください。",
        {std::to_wstring(App::minWrapColumns), std::to_wstring(App::maxWrapColumns)});
    MessageBoxW(hwnd, message.c_str(), app.language.text(L"WrapTitle", L"折り返し桁数"), MB_OK | MB_ICONWARNING);
    SetFocus(GetDlgItem(hwnd, id));
    SendDlgItemMessageW(hwnd, id, EM_SETSEL, 0, -1);
    return 0;
}

INT_PTR CALLBACK wrapDialog(HWND hwnd, UINT msg, WPARAM w, LPARAM) {
    if (msg == WM_INITDIALOG) {
        SetWindowTextW(hwnd, app.language.text(L"WrapTitle", L"折り返し桁数"));
        SetDlgItemTextW(hwnd, IDC_VALUE_LABEL, app.language.text(L"WrapColumnsLabel", L"桁数(&N)"));
        SetDlgItemTextW(hwnd, IDOK, L"OK");
        SetDlgItemTextW(hwnd, IDCANCEL, app.language.text(L"CancelButton", L"キャンセル"));
        SetDlgItemInt(hwnd, IDC_VALUE, app.wrapColumns, FALSE);
        SendDlgItemMessageW(hwnd, IDC_VALUE, EM_SETSEL, 0, -1);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(w) == IDOK) {
        if (const UINT columns = readWrapColumns(hwnd, IDC_VALUE)) EndDialog(hwnd, columns);
        return TRUE;
    }
    if (LOWORD(w) == IDCANCEL) { EndDialog(hwnd, 0); return TRUE; }
    return FALSE;
}

INT_PTR CALLBACK formatDialog(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_INITDIALOG) {
        SetWindowTextW(hwnd, app.language.text(L"SaveFormatTitle", L"文字・改行コード指定保存"));
        SetDlgItemTextW(hwnd, IDC_ENCODING_LABEL, app.language.text(L"EncodingLabel", L"文字コード(&E)"));
        SetDlgItemTextW(hwnd, IDC_NEWLINE_LABEL, app.language.text(L"NewlineLabel", L"改行コード(&N)"));
        SetDlgItemTextW(hwnd, IDOK, app.language.text(L"SaveButton", L"保存"));
        SetDlgItemTextW(hwnd, IDCANCEL, app.language.text(L"CancelButton", L"キャンセル"));
        auto* format = reinterpret_cast<Format*>(l);
        SetWindowLongPtrW(hwnd, DWLP_USER, l);
        for (int i = 1; i < _countof(encodingNames); ++i)
            SendDlgItemMessageW(hwnd, IDC_ENCODING, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(encodingNames[i]));
        for (const auto* name : newlineNames) SendDlgItemMessageW(hwnd, IDC_NEWLINE, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
        SendDlgItemMessageW(hwnd, IDC_ENCODING, CB_SETCURSEL, static_cast<int>(format->encoding) - 1, 0);
        SendDlgItemMessageW(hwnd, IDC_NEWLINE, CB_SETCURSEL, static_cast<int>(format->newline), 0);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(w) == IDOK) {
        auto* format = reinterpret_cast<Format*>(GetWindowLongPtrW(hwnd, DWLP_USER));
        format->encoding = static_cast<Encoding>(SendDlgItemMessageW(hwnd, IDC_ENCODING, CB_GETCURSEL, 0, 0) + 1);
        format->newline = static_cast<Newline>(SendDlgItemMessageW(hwnd, IDC_NEWLINE, CB_GETCURSEL, 0, 0));
        EndDialog(hwnd, IDOK);
        return TRUE;
    }
    if (LOWORD(w) == IDCANCEL) { EndDialog(hwnd, IDCANCEL); return TRUE; }
    return FALSE;
}

// Returns the button chosen: IDC_OVERWRITE, IDC_RELOAD or IDCANCEL. Enter alone never overwrites.
INT_PTR CALLBACK conflictDialog(HWND hwnd, UINT msg, WPARAM w, LPARAM) {
    if (msg == WM_INITDIALOG) {
        SendDlgItemMessageW(hwnd, IDC_CONFLICT_ICON, STM_SETICON, reinterpret_cast<WPARAM>(LoadIconW(nullptr, IDI_WARNING)), 0);
        SetDlgItemTextW(hwnd, IDC_CONFLICT_TEXT, app.language.text(L"SaveConflict",
            L"このファイルは、開いた後に他のプログラムによって変更されています。\n\n"
            L"上書き保存すると、その変更は失われます。読み込み直すと、ここでの編集内容は失われます。"));
        SetDlgItemTextW(hwnd, IDC_OVERWRITE, app.language.text(L"OverwriteButton", L"上書き保存(&S)"));
        SetDlgItemTextW(hwnd, IDC_RELOAD, app.language.text(L"ReloadButton", L"読み込み直す(&R)"));
        SetDlgItemTextW(hwnd, IDCANCEL, app.language.text(L"CancelButton", L"キャンセル"));
        MessageBeep(MB_ICONWARNING);
        SetFocus(GetDlgItem(hwnd, IDCANCEL));
        return FALSE;
    }
    if (msg != WM_COMMAND) return FALSE;
    const UINT id = LOWORD(w);
    if (id != IDC_OVERWRITE && id != IDC_RELOAD && id != IDCANCEL) return FALSE;
    EndDialog(hwnd, id);
    return TRUE;
}

void CALLBACK folderSignalled(void* watch, BOOLEAN) {
    PostMessageW(app.main, folderChanged, reinterpret_cast<WPARAM>(watch), 0);
}

// The dialog offers the face and the size only; weight and slant stay as the INI has them.
UINT_PTR CALLBACK fontHook(HWND hwnd, UINT msg, WPARAM, LPARAM) {
    if (msg == WM_INITDIALOG)
        for (int id : {stc2, cmb2}) ShowWindow(GetDlgItem(hwnd, id), SW_HIDE);
    return 0;
}

bool pickFont(HWND owner, int dpi, LOGFONTW& spec) {
    LOGFONTW value = spec;
    value.lfHeight = MulDiv(value.lfHeight, dpi, 96);
    CHOOSEFONTW dialog{sizeof(dialog)};
    dialog.hwndOwner = owner;
    dialog.lpLogFont = &value;
    dialog.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_FIXEDPITCHONLY | CF_LIMITSIZE | CF_ENABLEHOOK;
    dialog.lpfnHook = fontHook;
    dialog.nSizeMin = 6;
    dialog.nSizeMax = 60;
    if (!ChooseFontW(&dialog)) return false;
    spec.lfHeight = -MulDiv(dialog.iPointSize, 96, 720);
    wcsncpy_s(spec.lfFaceName, value.lfFaceName, _TRUNCATE);
    return true;
}

void writeFont(Ini& file, const wchar_t* section, const LOGFONTW& spec) {
    file.replace(section, {{L"Font", spec.lfFaceName}, {L"FontHeight", std::to_wstring(-spec.lfHeight)},
        {L"FontWeight", std::to_wstring(spec.lfWeight)}, {L"FontItalic", std::to_wstring(spec.lfItalic)}});
}

std::wstring pickLanguage(HWND owner) {
    const auto directory = folder(app.exe);
    const auto english = directory + englishIni;
    wchar_t name[32768]{};
    wcsncpy_s(name, english.c_str(), _TRUNCATE);
    std::wstring filter;
    appendFilter(filter, app.language.text(L"LanguageFiles", L"言語INIファイル (*.ini)"), L"*.ini");
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = owner;
    dialog.lpstrTitle = app.language.text(L"ChooseLanguageTitle", L"言語ファイルを選択");
    dialog.lpstrFilter = filter.c_str();
    dialog.lpstrFile = name;
    dialog.nMaxFile = _countof(name);
    dialog.lpstrInitialDir = directory.c_str();
    dialog.lpstrDefExt = L"ini";
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    return GetOpenFileNameW(&dialog) ? name : L"";
}

View languageSettingName(View name) {
    const auto directory = folder(app.exe);
    const auto selectedDirectory = folder(name);
    if (!selectedDirectory.empty() && CompareStringOrdinal(directory.c_str(), -1, selectedDirectory.c_str(), -1, TRUE) == CSTR_EQUAL)
        name.remove_prefix(selectedDirectory.size());
    return name;
}

enum OptionsPage { EditOptions, DisplayOptions, FontOptions, WindowOptions };

constexpr struct OptionFlag {
    OptionsPage page;
    int control;
    bool App::* member;
    const wchar_t* key;
    const wchar_t* labelKey;
    const wchar_t* label;
} optionFlags[] = {
    {EditOptions, IDC_OPT_AUTO_INDENT, &App::autoIndent, L"AutoIndent", L"MenuToggleIndent", L"オートインデント(&I)"},
    {EditOptions, IDC_OPT_MATCH_CASE, &App::matchCase, L"MatchCase", L"MatchCaseLabel", L"大文字と小文字を区別(&C)"},
    {EditOptions, IDC_OPT_ESCAPES, &App::searchEscapes, L"SearchEscapes", L"OptionsEscapes", L"検索・置換で \\n \\t \\\\ を展開(&E)"},
    {DisplayOptions, IDC_OPT_RULER, &App::ruler, L"Ruler", L"MenuToggleRuler", L"桁ルーラー(&R)"},
    {DisplayOptions, IDC_OPT_NUMBERS, &App::numbers, L"LineNumbers", L"MenuToggleNumbers", L"行番号(&L)"},
    {DisplayOptions, IDC_OPT_CURRENT, &App::current, L"CurrentLine", L"MenuToggleCurrent", L"現在行を強調(&H)"},
    {DisplayOptions, IDC_OPT_SPACES, &App::spaces, L"Spaces", L"MenuToggleSpaces", L"半角空白"},
    {DisplayOptions, IDC_OPT_FULL_SPACES, &App::fullSpaces, L"FullSpaces", L"MenuToggleFullSpaces", L"全角空白"},
    {DisplayOptions, IDC_OPT_TABS, &App::tabs, L"Tabs", L"MenuToggleTabs", L"タブ"},
    {DisplayOptions, IDC_OPT_EOL, &App::eol, L"LineEndings", L"MenuToggleEol", L"改行"},
    {DisplayOptions, IDC_OPT_EOF, &App::eof, L"EndOfFile", L"OptionsEof", L"EOF"},
    {WindowOptions, IDC_OPT_TOPMOST, &App::topmost, L"Topmost", L"MenuTopmost", L"常に手前に表示(&A)"}
};

constexpr struct FontOption {
    EditorFont App::* member;
    int label, value, button;
    const wchar_t* labelKey;
    const wchar_t* name;
} fontOptions[] = {
    {&App::textFont, IDC_OPT_TEXT_FONT_LABEL, IDC_OPT_TEXT_FONT_VALUE, IDC_OPT_TEXT_FONT, L"OptionsTextFont", L"本文"},
    {&App::lineNumberFont, IDC_OPT_LINE_FONT_LABEL, IDC_OPT_LINE_FONT_VALUE, IDC_OPT_LINE_FONT, L"OptionsNumberFont", L"行番号"},
    {&App::rulerFont, IDC_OPT_RULER_FONT_LABEL, IDC_OPT_RULER_FONT_VALUE, IDC_OPT_RULER_FONT, L"OptionsRulerFont", L"桁ルーラー"}
};

struct OptionsDraft {
    bool flags[_countof(optionFlags)]{};
    LOGFONTW fonts[_countof(fontOptions)]{};
    bool fontChanged[_countof(fontOptions)]{};
    unsigned tab = app.tab, wrapColumns = app.wrapColumns;
    WrapMode wrapMode = app.wrapMode;
    int theme = app.theme, defaultZoom = app.defaultZoom;
    std::wstring languageName = app.languageFile;
    Language selectedLanguage;
    bool languageChanged = false;

    OptionsDraft() {
        for (size_t i = 0; i < _countof(optionFlags); ++i) flags[i] = app.*optionFlags[i].member;
        for (size_t i = 0; i < _countof(fontOptions); ++i) fonts[i] = (app.*fontOptions[i].member).spec;
    }
};

struct OptionsPageData {
    OptionsPage page;
    OptionsDraft& draft;
};

std::wstring fontLabel(const LOGFONTW& spec) {
    const int quarterPoints = -spec.lfHeight * 3;
    constexpr const wchar_t* fractions[] = {L"", L".25", L".5", L".75"};
    return std::wstring(spec.lfFaceName) + L" (" + std::to_wstring(quarterPoints / 4) + fractions[quarterPoints % 4] + L" pt)";
}

void showFontChoice(HWND page, int id, const LOGFONTW& spec) { SetDlgItemTextW(page, id, fontLabel(spec).c_str()); }

void showLanguageChoice(HWND page, View name) {
    const auto shortName = name.substr(folder(name).size());
    const auto label = name.empty() ? std::wstring(app.language.text(L"OptionsJapanese", L"日本語（既定）")) : std::wstring(shortName);
    SetDlgItemTextW(page, IDC_OPT_LANGUAGE_VALUE, label.c_str());
}

void initOptionsPage(HWND hwnd, const OptionsPageData& data) {
    auto text = [&](int id, const wchar_t* key, const wchar_t* fallback) {
        SetDlgItemTextW(hwnd, id, app.language.text(key, fallback));
    };
    auto choices = [&](int id, std::initializer_list<const wchar_t*> labels, int current) {
        for (const auto* label : labels)
            SendDlgItemMessageW(hwnd, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        SendDlgItemMessageW(hwnd, id, CB_SETCURSEL, current, 0);
    };
    const auto& draft = data.draft;
    for (size_t i = 0; i < _countof(optionFlags); ++i) {
        const auto& flag = optionFlags[i];
        if (flag.page != data.page) continue;
        text(flag.control, flag.labelKey, flag.label);
        CheckDlgButton(hwnd, flag.control, draft.flags[i] ? BST_CHECKED : BST_UNCHECKED);
    }
    // The pages show the values in use, so say when a profile, not [Editor], supplied some of them.
    if (!app.profile.id.empty())
        SetDlgItemTextW(hwnd, IDC_OPT_PROFILE, app.language.format(L"OptionsProfile",
            L"プロファイル「{1}」を適用中です。プロファイルが上書きした項目は、その値を表示しています。", {app.profile.id}).c_str());
    switch (data.page) {
    case EditOptions:
        text(IDC_OPT_TAB_LABEL, L"MenuTabWidth", L"タブ幅(&T)");
        choices(IDC_OPT_TAB, {app.language.text(L"MenuTab4", L"4 桁"), app.language.text(L"MenuTab8", L"8 桁")}, draft.tab == 8);
        break;
    case DisplayOptions: {
        const auto label = app.language.format(L"DefaultZoomLabel", L"既定の倍率(&Z)（{1}～{2}%）",
            {std::to_wstring(App::minZoom), std::to_wstring(App::maxZoom)});
        SetDlgItemTextW(hwnd, IDC_VALUE_LABEL, label.c_str());
        SetDlgItemInt(hwnd, IDC_VALUE, draft.defaultZoom, FALSE);
        text(IDC_OPT_WRAP_MODE_LABEL, L"WrapModeLabel", L"折り返し(&W)");
        choices(IDC_OPT_WRAP_MODE, {app.language.text(L"WrapModeOff", L"折り返さない"),
            app.language.text(L"WrapModeColumns", L"指定桁で折り返す"),
            app.language.text(L"WrapModeWindow", L"画面右端で折り返す")}, static_cast<int>(draft.wrapMode));
        text(IDC_OPT_WRAP_COLUMNS_LABEL, L"WrapColumnsLabel", L"桁数(&N)");
        SetDlgItemInt(hwnd, IDC_OPT_WRAP_COLUMNS, draft.wrapColumns, FALSE);
        text(IDC_OPT_THEME_LABEL, L"MenuTheme", L"テーマ(&C)");
        choices(IDC_OPT_THEME, {app.language.text(L"MenuLight", L"ライト"), app.language.text(L"MenuDark", L"ダーク"),
            app.language.text(L"MenuBlue", L"ダークブルー")}, draft.theme);
        break;
    }
    case FontOptions:
        for (size_t i = 0; i < _countof(fontOptions); ++i) {
            const auto& font = fontOptions[i];
            text(font.label, font.labelKey, font.name);
            text(font.button, L"OptionsChange", L"変更…");
            showFontChoice(hwnd, font.value, draft.fonts[i]);
        }
        break;
    case WindowOptions:
        text(IDC_OPT_LANGUAGE_LABEL, L"OptionsLanguage", L"表示言語");
        text(IDC_OPT_LANGUAGE, L"MenuChooseLanguage", L"言語ファイルを選択(&S)…");
        text(IDC_OPT_JAPANESE, L"OptionsUseJapanese", L"日本語に戻す(&J)");
        showLanguageChoice(hwnd, draft.languageName);
        break;
    }
}

bool collectOptionsPage(HWND hwnd, const OptionsPageData& data) {
    auto& draft = data.draft;
    if (data.page == DisplayOptions) {
        wchar_t input[5];
        const int length = GetDlgItemTextW(hwnd, IDC_VALUE, input, _countof(input));
        const bool digits = length > 0 && length < 4 &&
            std::all_of(input, input + length, [](wchar_t c) { return c >= L'0' && c <= L'9'; });
        const UINT value = digits ? GetDlgItemInt(hwnd, IDC_VALUE, nullptr, FALSE) : 0;
        if (value < App::minZoom || value > App::maxZoom) {
            const auto warning = app.language.format(L"InvalidZoom", L"{1}～{2}の整数を入力してください。",
                {std::to_wstring(App::minZoom), std::to_wstring(App::maxZoom)});
            MessageBoxW(GetParent(hwnd), warning.c_str(), app.language.text(L"OptionsTitle", L"オプション"), MB_OK | MB_ICONWARNING);
            return false;
        }
        draft.defaultZoom = static_cast<int>(value);
        draft.wrapColumns = readWrapColumns(hwnd, IDC_OPT_WRAP_COLUMNS);
        if (!draft.wrapColumns) return false;
        const auto wrapMode = SendDlgItemMessageW(hwnd, IDC_OPT_WRAP_MODE, CB_GETCURSEL, 0, 0);
        if (wrapMode != CB_ERR) draft.wrapMode = static_cast<WrapMode>(wrapMode);
        const auto theme = SendDlgItemMessageW(hwnd, IDC_OPT_THEME, CB_GETCURSEL, 0, 0);
        if (theme != CB_ERR) draft.theme = static_cast<int>(theme);
    }
    if (data.page == EditOptions)
        draft.tab = SendDlgItemMessageW(hwnd, IDC_OPT_TAB, CB_GETCURSEL, 0, 0) == 1 ? 8 : 4;
    for (size_t i = 0; i < _countof(optionFlags); ++i) {
        const auto& flag = optionFlags[i];
        if (flag.page == data.page) draft.flags[i] = IsDlgButtonChecked(hwnd, flag.control) == BST_CHECKED;
    }
    return true;
}

INT_PTR CALLBACK optionsPage(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    try {
        if (msg == WM_INITDIALOG) {
            const auto* page = reinterpret_cast<const PROPSHEETPAGEW*>(l);
            const auto* data = reinterpret_cast<const OptionsPageData*>(page->lParam);
            SetWindowLongPtrW(hwnd, DWLP_USER, page->lParam);
            initOptionsPage(hwnd, *data);
            return TRUE;
        }
        const auto* data = reinterpret_cast<const OptionsPageData*>(GetWindowLongPtrW(hwnd, DWLP_USER));
        if (!data) return FALSE;
        auto& draft = data->draft;
        if (msg == WM_NOTIFY && reinterpret_cast<const NMHDR*>(l)->code == PSN_APPLY) {
            SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, collectOptionsPage(hwnd, *data) ? PSNRET_NOERROR : PSNRET_INVALID);
            return TRUE;
        }
        if (msg != WM_COMMAND || HIWORD(w) != BN_CLICKED) return FALSE;
        const int id = LOWORD(w);
        if (id == IDC_OPT_LANGUAGE || id == IDC_OPT_JAPANESE) {
            auto name = id == IDC_OPT_LANGUAGE ? pickLanguage(hwnd) : std::wstring{};
            if (id == IDC_OPT_LANGUAGE && name.empty()) return TRUE;
            if (!draft.selectedLanguage.load(name)) {
                MessageBoxW(GetParent(hwnd), app.language.text(L"InvalidLanguageFile",
                    L"言語ファイルを読み込めませんでした。UTF-8の言語INIを選んでください。"),
                    app.language.text(L"OptionsTitle", L"オプション"), MB_OK | MB_ICONWARNING);
                return TRUE;
            }
            draft.languageName = std::move(name);
            draft.languageChanged = true;
            showLanguageChoice(hwnd, draft.languageName);
            return TRUE;
        }
        for (size_t i = 0; i < _countof(fontOptions); ++i) {
            if (id != fontOptions[i].button) continue;
            if (pickFont(hwnd, app.dpi, draft.fonts[i])) {
                draft.fontChanged[i] = true;
                showFontChoice(hwnd, fontOptions[i].value, draft.fonts[i]);
            }
            return TRUE;
        }
    } catch (const std::exception&) {
        MessageBoxW(GetParent(hwnd), app.language.text(L"OperationFailed", L"操作を完了できませんでした。"),
            app.language.text(L"OptionsTitle", L"オプション"), MB_OK | MB_ICONERROR);
        if (msg == WM_NOTIFY) {
            SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, PSNRET_INVALID);
            return TRUE;
        }
    }
    return FALSE;
}

int CALLBACK initOptionsSheet(HWND hwnd, UINT msg, LPARAM) {
    if (msg == PSCB_INITIALIZED)
        SetDlgItemTextW(hwnd, IDCANCEL, app.language.text(L"CancelButton", L"キャンセル"));
    return 0;
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    try {
        switch (msg) {
        case WM_NCCREATE:
            app.main = hwnd;
            return DefWindowProcW(hwnd, msg, w, l);
        case WM_CREATE: app.initialize(); return 0;
        case WM_SIZE: if (w != SIZE_MINIMIZED) app.resize(); return 0;
        case WM_ENTERSIZEMOVE:
            app.sizing = true;
            app.sizingTop = app.displayLine(std::min(app.scrollY, app.displayRows() - 1)).start;
            return 0;
        case WM_EXITSIZEMOVE:
            app.sizing = false;
            app.sizingTop = absent;
            app.refresh(false);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* layout = reinterpret_cast<MINMAXINFO*>(l);
            layout->ptMinTrackSize = {app.px(390), app.px(225)};
            return 0;
        }
        case WM_DPICHANGED: {
            app.dpi = HIWORD(w);
            app.setFonts();
            const auto* rect = reinterpret_cast<const RECT*>(l);
            SetWindowPos(hwnd, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
            app.refresh(false);
            return 0;
        }
        case WM_PAINT: app.paint(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_CLOSE: if (app.confirm()) DestroyWindow(hwnd); return 0;
        case WM_QUERYENDSESSION: return app.confirm() ? TRUE : FALSE;
        case WM_DESTROY:
            app.unfollow();
            if (app.search) DestroyWindow(app.search);
            PostQuitMessage(0);
            return 0;
        case WM_ACTIVATEAPP:
            if (w) app.checkDisk();
            break;
        case folderChanged:
            if (reinterpret_cast<HANDLE>(w) == app.watch) SetTimer(hwnd, watchTimer, watchDelay, nullptr);
            return 0;
        case WM_INITMENUPOPUP: app.menuState(reinterpret_cast<HMENU>(w)); return 0;
        case WM_COMMAND: app.command(LOWORD(w)); return 0;
        case WM_VSCROLL: app.scroll(false, LOWORD(w)); return 0;
        case WM_HSCROLL: app.scroll(true, LOWORD(w)); return 0;
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
            if (msg == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(w) & MK_CONTROL)) {
                app.zoomWheel += GET_WHEEL_DELTA_WPARAM(w);
                const int steps = app.zoomWheel / WHEEL_DELTA;
                app.zoomWheel %= WHEEL_DELTA;
                if (steps) app.setZoom(app.zoom + steps * App::zoomStep);
                return 0;
            }
            app.wheel += GET_WHEEL_DELTA_WPARAM(w);
            const int steps = app.wheel / WHEEL_DELTA;
            app.wheel %= WHEEL_DELTA;
            if (!steps) return 0;
            const bool horizontal = msg == WM_MOUSEHWHEEL || (GET_KEYSTATE_WPARAM(w) & MK_SHIFT);
            const int direction = msg == WM_MOUSEHWHEEL ? -steps : steps;
            UINT lines = 3;
            SystemParametersInfoW(horizontal ? SPI_GETWHEELSCROLLCHARS : SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            if (lines == WHEEL_PAGESCROLL) app.scroll(horizontal, direction > 0 ? SB_PAGEUP : SB_PAGEDOWN);
            else app.scroll(horizontal, direction > 0 ? SB_LINEUP : SB_LINEDOWN, std::abs(steps) * static_cast<int>(lines));
            return 0;
        }
        case WM_SETFOCUS:
            app.createCaret();
            app.syncCaret();
            return 0;
        case WM_KILLFOCUS:
            if (app.hasCaret) DestroyCaret();
            app.hasCaret = app.caretShown = false;
            app.pendingHigh = 0;
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCLIENT) {
                POINT p;
                GetCursorPos(&p);
                ScreenToClient(hwnd, &p);
                SetCursor(LoadCursorW(nullptr, p.x >= app.gutter && p.y >= app.rulerHeight && p.y < app.area.bottom ? IDC_IBEAM : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN: {
            const POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            SetFocus(hwnd);
            if (p.y < app.rulerHeight || p.y >= app.area.bottom) return 0;
            SetCapture(hwnd);
            app.dragging = true;
            SetTimer(hwnd, dragTimer, 35, nullptr);
            app.drag(p, true);
            return 0;
        }
        case WM_LBUTTONUP:
            if (app.dragging) {
                app.drag({GET_X_LPARAM(l), GET_Y_LPARAM(l)}, false);
                ReleaseCapture();
            }
            return 0;
        case WM_CAPTURECHANGED:
            KillTimer(hwnd, dragTimer);
            app.dragging = false;
            return 0;
        case WM_MOUSEMOVE:
            if (app.dragging) app.drag({GET_X_LPARAM(l), GET_Y_LPARAM(l)}, false);
            return 0;
        case WM_TIMER:
            if (w == watchTimer) {
                KillTimer(hwnd, watchTimer);
                // Asked for first, so that a change made during the check is signalled.
                app.awaitChange();
                app.checkDisk();
            }
            if (w == dragTimer && app.dragging) {
                POINT p;
                GetCursorPos(&p);
                ScreenToClient(hwnd, &p);
                if (p.x < 0 || p.x >= app.area.right || p.y < app.rulerHeight || p.y >= app.area.bottom) app.drag(p, false);
            }
            return 0;
        case WM_LBUTTONDBLCLK:
            if (GET_Y_LPARAM(l) >= app.rulerHeight) app.selectWord(app.displayOffset(app.hit({GET_X_LPARAM(l), GET_Y_LPARAM(l)})));
            return 0;
        case WM_CONTEXTMENU: app.context({GET_X_LPARAM(l), GET_Y_LPARAM(l)}); return 0;
        case WM_KEYDOWN:
            if (!app.composing) app.key(static_cast<UINT>(w));
            return 0;
        case WM_SYSKEYDOWN:
            if (GetKeyState(VK_SHIFT) < 0 && GetKeyState(VK_MENU) < 0 && w >= VK_LEFT && w <= VK_DOWN) {
                app.key(static_cast<UINT>(w)); return 0;
            }
            break;
        case WM_CHAR: {
            const auto c = static_cast<wchar_t>(w);
            if (high(c)) { app.pendingHigh = c; return 0; }
            if (low(c)) {
                if (app.pendingHigh) { const wchar_t pair[]{app.pendingHigh, c}; app.type(View(pair, 2)); }
            } else if (c >= 32 && c != 127) app.type(View(&c, 1));
            app.pendingHigh = 0;
            return 0;
        }
        case WM_UNICHAR:
            if (w == UNICODE_NOCHAR) return TRUE;
            if (w >= 32 && w < 0x10000 && !high(static_cast<wchar_t>(w)) && !low(static_cast<wchar_t>(w))) {
                const auto c = static_cast<wchar_t>(w);
                app.type(View(&c, 1));
            } else if (w >= 0x10000 && w <= 0x10ffff) {
                const wchar_t pair[]{static_cast<wchar_t>(0xd800 + ((w - 0x10000) >> 10)), static_cast<wchar_t>(0xdc00 + (w & 1023))};
                app.type(View(pair, 2));
            }
            return TRUE;
        case WM_IME_SETCONTEXT:
            l &= ~ISC_SHOWUICOMPOSITIONWINDOW;
            break;
        case WM_IME_STARTCOMPOSITION: app.composing = true; app.syncCaret(); return 0;
        case WM_IME_COMPOSITION: app.updateIme(l); return 0;
        case WM_IME_ENDCOMPOSITION: app.composing = false; app.composition.clear(); app.refresh(); return 0;
        case WM_DROPFILES: app.drop(reinterpret_cast<HDROP>(w)); return 0;
        }
    } catch (const std::bad_alloc&) { app.alert(app.language.text(L"OutOfMemory", L"操作に必要なメモリを確保できませんでした。")); }
    catch (const std::length_error&) { app.alert(app.language.text(L"DocumentTooLarge", L"テキストが編集できるサイズを超えています。")); }
    catch (const std::exception&) { app.alert(app.language.text(L"OperationFailed", L"操作を完了できませんでした。")); }
    if (msg == WM_CREATE) return -1;
    return DefWindowProcW(hwnd, msg, w, l);
}

#define CTRL FCONTROL | FVIRTKEY
#define CTRL_SHIFT FSHIFT | FCONTROL | FVIRTKEY
#define SHIFT FSHIFT | FVIRTKEY
#define ALT FALT | FVIRTKEY

ACCEL keys[] = {
    {CTRL, 'N', New}, {CTRL, 'O', Open}, {CTRL, 'S', Save}, {CTRL_SHIFT, 'S', SaveAs},
    {FVIRTKEY, VK_F5, Reload}, {CTRL, 'W', Close}, {CTRL, 'E', SaveClose}, {CTRL_SHIFT, 'N', ReadOnly},
    {CTRL, 'Z', Undo}, {ALT, VK_BACK, Undo}, {CTRL, 'Y', Redo}, {CTRL, 'X', Cut}, {SHIFT, VK_DELETE, Cut},
    {CTRL, 'C', Copy}, {CTRL, VK_INSERT, Copy}, {CTRL, 'V', Paste}, {SHIFT, VK_INSERT, Paste},
    {CTRL, 'K', PasteBlock}, {CTRL, 'A', SelectAll}, {CTRL, 'B', SelectRectangle}, {CTRL, VK_RETURN, DeleteLine},
    {CTRL, 'L', Lower}, {CTRL_SHIFT, 'L', Upper}, {CTRL_SHIFT, 'G', FullWidth}, {CTRL, 'I', Indent},
    {CTRL_SHIFT, 'I', SpaceIndent}, {CTRL_SHIFT, 'U', SpaceUnindent}, {CTRL, 'F', Search}, {CTRL, 'R', Replace},
    {FVIRTKEY, VK_F3, Next}, {SHIFT, VK_F3, Prior}, {CTRL, 'G', GoLine}, {CTRL, 'J', GoLine},
    {CTRL, VK_OEM_4, MatchBracket}, {FVIRTKEY, VK_F12, Tag}, {FVIRTKEY, VK_F4, FileSize},
    {CTRL, VK_OEM_PLUS, ZoomIn}, {CTRL_SHIFT, VK_OEM_PLUS, ZoomIn}, {CTRL, VK_ADD, ZoomIn},
    {CTRL, VK_OEM_MINUS, ZoomOut}, {CTRL, VK_SUBTRACT, ZoomOut},
    {CTRL, '0', ZoomReset}, {CTRL, VK_NUMPAD0, ZoomReset}, {CTRL_SHIFT, 'W', ToggleWrap}
};

#undef CTRL
#undef CTRL_SHIFT
#undef SHIFT
#undef ALT

}

bool Language::load(const std::wstring& path) {
    if (path.empty()) {
        strings_.clear();
        return true;
    }
    const Ini file(path, Ini::Mode::Utf8ReadOnly);
    // Sorted by key for text(); the first of several entries with the same key is the one that counts.
    std::vector<Ini::Entry> strings;
    for (auto& entry : file.entries(L"Strings")) {
        if (entry.second.empty()) continue;
        const auto at = std::lower_bound(strings.begin(), strings.end(), entry.first,
            [](const auto& existing, const std::wstring& key) { return existing.first < key; });
        if (at != strings.end() && at->first == entry.first) continue;
        entry.second = unescape(entry.second, Newline::Lf);
        strings.insert(at, std::move(entry));
    }
    if (strings.empty()) return false;
    strings_ = std::move(strings);
    return true;
}

const wchar_t* Language::text(View key, const wchar_t* fallback) const {
    const auto found = std::lower_bound(strings_.begin(), strings_.end(), key,
        [](const auto& entry, View key) { return entry.first < key; });
    return found != strings_.end() && found->first == key ? found->second.c_str() : fallback;
}

std::wstring Language::format(View key, const wchar_t* fallback, std::initializer_list<View> values) const {
    const View pattern = text(key, fallback);
    std::wstring result;
    result.reserve(pattern.size());
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == L'{' && i + 2 < pattern.size() && pattern[i + 2] == L'}') {
            const auto index = static_cast<size_t>(pattern[i + 1] - L'1');
            if (index < values.size()) {
                result.append(values.begin()[index]);
                i += 2;
                continue;
            }
        }
        result += pattern[i];
    }
    return result;
}

void App::setting(const wchar_t* key, int value) {
    Ini file(ini);
    file.set(prefs, key, std::to_wstring(value));
    if (!file.save()) note(language.text(L"SettingsSaveFailed", L"設定を保存できませんでした。"));
}

// The settings a profile may override: source's section id wins over [Editor] for each key it holds.
static void readView(App& a, const Ini& file, const Ini* source, const std::wstring& id) {
    auto read = [&](const wchar_t* key, UINT fallback) {
        return source && !source->text(id, key).empty() ? source->number(id, key, fallback) : file.number(prefs, key, fallback);
    };
    a.tab = read(L"TabWidth", 4) == 8 ? 8 : 4;
    const auto oldWrapMode = read(L"WrapEnabled", 0) ? WrapMode::Columns : WrapMode::Off;
    const auto mode = read(wrapModeSetting, static_cast<int>(oldWrapMode));
    a.wrapMode = mode <= static_cast<UINT>(WrapMode::Window) ? static_cast<WrapMode>(mode) : oldWrapMode;
    const auto columns = read(wrapColumnsSetting, App::defaultWrapColumns);
    a.wrapColumns = columns >= App::minWrapColumns && columns <= App::maxWrapColumns ? columns : App::defaultWrapColumns;
    a.numbers = read(L"LineNumbers", 1) != 0;
    a.ruler = read(L"Ruler", 1) != 0;
    a.spaces = read(L"Spaces", 0) != 0;
    a.fullSpaces = read(L"FullSpaces", 0) != 0;
    a.tabs = read(L"Tabs", 1) != 0;
    a.eol = read(L"LineEndings", 1) != 0;
    a.eof = read(L"EndOfFile", 1) != 0;
    a.current = read(L"CurrentLine", 1) != 0;
    a.autoIndent = read(L"AutoIndent", 0) != 0;
}

std::wstring App::applyProfile() {
    auto trimmed = [](View text) {
        const auto first = text.find_first_not_of(L" \t");
        return first == View::npos ? std::wstring() : std::wstring(text.substr(first, text.find_last_not_of(L" \t") - first + 1));
    };
    const Ini file(ini);
    std::optional<Ini> source;
    std::wstring link, id;
    const size_t dot = path.find_last_of(L".\\/");
    if (dot != std::wstring::npos && path[dot] == L'.' && dot + 1 < path.size()) {
        const std::wstring extension = path.substr(dot + 1);
        link = file.text(profilesGroup, extension);
        if (link.empty()) link = file.text(profilesGroup, L"." + extension);
    }
    if (!link.empty()) {
        // "file|section"; both parts are required.
        const size_t bar = link.find(L'|');
        std::wstring name = trimmed(View(link).substr(0, bar));
        if (bar != std::wstring::npos) id = trimmed(View(link).substr(bar + 1));
        if (!name.empty() && !id.empty()) {
            if (name.find(L':') == std::wstring::npos && name.front() != L'\\' && name.front() != L'/') name = folder(exe) + name;
            source.emplace(name, Ini::Mode::Utf8ReadOnly);
            if (source->entries(id).empty()) source.reset();
        }
    }
    readView(*this, file, source ? &*source : nullptr, id);
    profile = {};
    if (source) {
        profile.id = id;
        for (const auto& [key, value] : source->entries(id)) {
            auto is = [&](const wchar_t* name) { return CompareStringOrdinal(key.c_str(), -1, name, -1, TRUE) == CSTR_EQUAL; };
            // Keys that take several values may be numbered: Keywords, Keywords2, BlockComment2 and so on.
            auto begins = [&](View name) {
                return key.size() >= name.size() && CompareStringOrdinal(key.c_str(), static_cast<int>(name.size()),
                    name.data(), static_cast<int>(name.size()), TRUE) == CSTR_EQUAL;
            };
            auto words = [&](std::vector<std::wstring>& list) {
                for (size_t at = 0; (at = value.find_first_not_of(L" \t", at)) != std::wstring::npos;) {
                    const size_t end = std::min(value.find_first_of(L" \t", at), value.size());
                    list.emplace_back(value, at, end - at);
                    at = end;
                }
            };
            if (begins(L"Keywords")) words(profile.keywords);
            else if (begins(L"BlockComment") || begins(L"BlockString")) {
                // "open close", separated by blanks.
                std::vector<std::wstring> pair;
                words(pair);
                if (pair.size() == 2 && profile.blocks.size() < Profile::maxBlocks)
                    profile.blocks.push_back({pair[0], pair[1], begins(L"BlockString") ? Kind::String : Kind::Comment});
            }
            else if (is(L"Tags")) profile.tags = value != L"0";
            else if (is(L"Embed")) {
                words(profile.embed);
                for (auto& name : profile.embed) CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
            }
            else if (is(L"Heading")) profile.heading = value;
            else if (is(L"Blockquote")) profile.blockquote = value;
            else if (is(L"Strong")) words(profile.strong);
            else if (is(L"WordChars")) profile.wordChars = value;
            else if (is(L"LineComment")) words(profile.lineComments);
            else if (is(L"Quotes")) profile.quotes = value;
            else if (is(L"Escape")) profile.escape = value.empty() ? 0 : value.front();
            else if (is(L"KeywordBold")) profile.keywordBold = value != L"0";
            else if (is(L"KeywordCase")) profile.keywordCase = value != L"0";
            else if (is(L"CommentColor")) profile.colors[0] = value;
            else if (is(L"StringColor")) profile.colors[1] = value;
            else if (is(L"KeywordColor")) profile.colors[2] = value;
        }
        if (!profile.keywordCase)
            for (auto& word : profile.keywords) CharLowerBuffW(word.data(), static_cast<DWORD>(word.size()));
        std::sort(profile.keywords.begin(), profile.keywords.end());
    }
    setSyntaxColors();
    syntaxVersion = UINT64_MAX;
    widest = 0;
    return link.empty() || source ? std::wstring()
        : language.format(L"ProfileLoadFailed", L"プロファイルを読み込めませんでした: {1}", {link});
}

void App::readSettings() {
    const Ini file(ini);
    languageFile = file.text(prefs, languageSetting);
    if (!languageFile.empty() && folder(languageFile).empty() && languageFile.find(L':') == View::npos) {
        const auto directory = folder(exe);
        const auto oldEnglishNames = {L"English.ini", L"Language.en.ini"};
        const bool oldEnglishName = std::any_of(oldEnglishNames.begin(), oldEnglishNames.end(), [&](const wchar_t* name) {
            return CompareStringOrdinal(languageFile.c_str(), -1, name, -1, TRUE) == CSTR_EQUAL;
        });
        if (oldEnglishName && GetFileAttributesW((directory + languageFile).c_str()) == INVALID_FILE_ATTRIBUTES)
            languageFile = englishIni;
        languageFile = directory + languageFile;
    }
    if (!language.load(languageFile)) {
        languageFile.clear();
        language.load(L"");
    }
    auto read = [&](const wchar_t* key, int fallback, const wchar_t* group = prefs) {
        return file.number(group, key, fallback);
    };
    const UINT savedZoom = read(defaultZoomSetting, normalZoom);
    defaultZoom = savedZoom >= minZoom && savedZoom <= maxZoom ? static_cast<int>(savedZoom) : normalZoom;
    zoom = defaultZoom;
    theme = std::min(2u, read(L"Theme", 0));
    readView(*this, file, nullptr, {});
    topmost = read(L"Topmost", 0) != 0;
    matchCase = read(L"MatchCase", 0) != 0;
    searchReverse = read(L"SearchUp", 0) != 0;
    searchEscapes = read(L"SearchEscapes", 1) != 0;
    const auto legacyFace = file.text(prefs, L"Font", L"ＭＳ ゴシック");
    const int legacyHeight = std::clamp(read(L"FontHeight", 16), 8u, 80u);
    const int legacyWeight = std::clamp(read(L"FontWeight", FW_NORMAL), 100u, 900u);
    const int legacyItalic = read(L"FontItalic", 0) != 0;
    for (auto* font : {&textFont, &lineNumberFont, &rulerFont}) {
        auto& spec = font->spec;
        // The ruler is smaller than the text unless a size is set for it.
        const int defaultHeight = font == &rulerFont ? std::max(8, legacyHeight * 5 / 8) : legacyHeight;
        spec.lfHeight = -static_cast<LONG>(std::clamp(read(L"FontHeight", defaultHeight, font->section), 8u, 80u));
        spec.lfWeight = std::clamp(read(L"FontWeight", legacyWeight, font->section), 100u, 900u);
        spec.lfItalic = read(L"FontItalic", legacyItalic, font->section) != 0;
        spec.lfCharSet = DEFAULT_CHARSET;
        spec.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
        spec.lfQuality = CLEARTYPE_QUALITY;
        const auto face = file.text(font->section, L"Font", legacyFace);
        wcsncpy_s(spec.lfFaceName, face.c_str(), _TRUNCATE);
    }
}

void App::chooseFont(EditorFont& font) {
    if (!pickFont(main, dpi, font.spec)) return;
    Ini file(ini);
    writeFont(file, font.section, font.spec);
    if (!file.save()) note(language.text(L"SettingsSaveFailed", L"設定を保存できませんでした。"));
    setFonts();
    refresh();
}

void App::chooseLanguage() {
    const auto name = pickLanguage(main);
    if (!name.empty()) changeLanguage(name);
}

void App::changeLanguage(const std::wstring& name) {
    if (!language.load(name)) {
        alert(language.text(L"InvalidLanguageFile", L"言語ファイルを読み込めませんでした。UTF-8の言語INIを選んでください。"));
        return;
    }
    languageFile = name;
    localize();
    setFonts();
    refresh(false);

    Ini file(ini);
    file.set(prefs, languageSetting, languageSettingName(name));
    if (!file.save()) note(language.text(L"SettingsSaveFailed", L"設定を保存できませんでした。"));
}

void App::localize() {
    menu();
    statusNote.clear();
    if (search) {
        localizeSearch();
        SetDlgItemTextW(search, IDC_MATCHES, L"");
    }
    refreshTitle();
}

void App::showOptions(bool openZoom) {
    OptionsDraft draft;
    OptionsPageData data[] = {{EditOptions, draft}, {DisplayOptions, draft}, {FontOptions, draft}, {WindowOptions, draft}};
    const int templates[] = {IDD_OPTIONS_EDIT, IDD_OPTIONS_DISPLAY, IDD_OPTIONS_FONTS, IDD_OPTIONS_WINDOW};
    const wchar_t* titles[] = {language.text(L"OptionsEditingTab", L"編集・検索"), language.text(L"OptionsDisplayTab", L"表示"),
        language.text(L"OptionsFontsTab", L"フォント"), language.text(L"OptionsWindowTab", L"ウィンドウ・言語")};
    PROPSHEETPAGEW pages[_countof(data)]{};
    for (size_t i = 0; i < _countof(pages); ++i) {
        pages[i].dwSize = sizeof(pages[i]);
        pages[i].dwFlags = PSP_USETITLE;
        pages[i].hInstance = instance;
        pages[i].pszTemplate = MAKEINTRESOURCEW(templates[i]);
        pages[i].pszTitle = titles[i];
        pages[i].pfnDlgProc = optionsPage;
        pages[i].lParam = reinterpret_cast<LPARAM>(&data[i]);
    }
    PROPSHEETHEADERW sheet{sizeof(sheet)};
    sheet.dwFlags = PSH_PROPSHEETPAGE | PSH_NOAPPLYNOW | PSH_NOCONTEXTHELP | PSH_USECALLBACK;
    sheet.pfnCallback = initOptionsSheet;
    sheet.hwndParent = main;
    sheet.hInstance = instance;
    sheet.pszCaption = language.text(L"OptionsTitle", L"オプション");
    sheet.nPages = _countof(pages);
    sheet.nStartPage = openZoom ? DisplayOptions : EditOptions;
    sheet.ppsp = pages;
    if (PropertySheetW(&sheet) <= 0) return;

    const bool zoomChanged = draft.defaultZoom != defaultZoom;
    const bool themeChanged = draft.theme != theme;
    const bool wasTopmost = topmost;
    const bool wasWrapped = wrapMode != WrapMode::Off;
    const bool fontsChanged = std::any_of(std::begin(draft.fontChanged), std::end(draft.fontChanged), [](bool value) { return value; });
    {
        Ini file(ini);
        bool changed = fontsChanged || draft.languageChanged;
        auto write = [&](const wchar_t* key, int value, int previous) {
            if (value == previous) return;
            file.set(prefs, key, std::to_wstring(value));
            changed = true;
        };
        for (size_t i = 0; i < _countof(optionFlags); ++i)
            write(optionFlags[i].key, draft.flags[i], this->*optionFlags[i].member);
        for (size_t i = 0; i < _countof(fontOptions); ++i)
            if (draft.fontChanged[i]) writeFont(file, (this->*fontOptions[i].member).section, draft.fonts[i]);
        write(L"TabWidth", draft.tab, tab);
        write(wrapColumnsSetting, draft.wrapColumns, wrapColumns);
        write(wrapModeSetting, static_cast<int>(draft.wrapMode), static_cast<int>(wrapMode));
        write(L"Theme", draft.theme, theme);
        write(defaultZoomSetting, draft.defaultZoom, defaultZoom);
        if (draft.languageChanged) file.set(prefs, languageSetting, languageSettingName(draft.languageName));
        if (!changed) return;
        if (!file.save()) {
            note(language.text(L"SettingsSaveFailed", L"設定を保存できませんでした。"));
            return;
        }
    }

    for (size_t i = 0; i < _countof(optionFlags); ++i) this->*optionFlags[i].member = draft.flags[i];
    for (size_t i = 0; i < _countof(fontOptions); ++i) (this->*fontOptions[i].member).spec = draft.fonts[i];
    tab = draft.tab;
    wrapColumns = draft.wrapColumns;
    wrapMode = draft.wrapMode;
    theme = draft.theme;
    defaultZoom = draft.defaultZoom;
    if (zoomChanged) zoom = defaultZoom;
    if (draft.languageChanged) {
        language = std::move(draft.selectedLanguage);
        languageFile = std::move(draft.languageName);
        localize();
    }
    if (search) {
        CheckDlgButton(search, IDC_CASE, matchCase ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(search, IDC_ESCAPES, searchEscapes ? BST_CHECKED : BST_UNCHECKED);
    }
    if (wasTopmost != topmost) SetWindowPos(main, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (themeChanged) setTheme();
    if (fontsChanged || zoomChanged || draft.languageChanged) setFonts();
    widest = 0;
    refresh(wasWrapped || wrapMode != WrapMode::Off);
}

void App::initialize() {
    dpi = GetDpiForWindow(main);
    if (!dpi) dpi = 96;
    readSettings();
    setFonts();
    setTheme();
    menu();
    status = CreateStatusWindowW(WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, L"", main, 1);
    blockClipboard = RegisterClipboardFormatW(L"TPadLike.RectangularSelection.v1");
    DragAcceptFiles(main, TRUE);
    if (topmost) SetWindowPos(main, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    refreshTitle();
    resize();
}

void App::menu() {
    HMENU bar = CreateMenu();
    HMENU file = submenu(bar, language.text(L"MenuFile", L"ファイル(&F)"));
    item(file, New, language.text(L"MenuNew", L"新規作成(&N)\tCtrl+N"));
    item(file, Open, language.text(L"MenuOpen", L"開く(&O)…\tCtrl+O"));
    HMENU recent = submenu(file, language.text(L"MenuRecent", L"最近使ったファイル(&R)"));
    item(recent, RecentFirst, language.text(L"NoRecentFiles", L"履歴なし"));
    separator(file);
    item(file, Save, language.text(L"MenuSave", L"上書き保存(&S)\tCtrl+S"));
    item(file, SaveAs, language.text(L"MenuSaveAs", L"名前を付けて保存(&A)…\tCtrl+Shift+S"));
    item(file, SaveFormat, language.text(L"MenuSaveFormat", L"文字・改行コード指定保存(&E)…"));
    item(file, Reload, language.text(L"MenuReload", L"再読み込み(&L)\tF5"));
    HMENU reload = submenu(file, language.text(L"MenuReloadEncoding", L"文字コード指定で再読み込み(&C)"));
    item(reload, ReloadUtf8, L"UTF-8N");
    item(reload, ReloadBom, L"UTF-8 BOM");
    item(reload, Reload932, L"Shift_JIS (CP932)");
    item(reload, ReloadUtf16, L"UTF-16 LE");
    separator(file);
    item(file, ReadOnly, language.text(L"MenuReadOnly", L"読み取り専用(&D)\tCtrl+Shift+N"));
    item(file, SaveClose, language.text(L"MenuSaveClose", L"保存して閉じる(&V)\tCtrl+E"));
    item(file, Close, language.text(L"MenuClose", L"閉じる(&X)\tCtrl+W"));

    HMENU edit = submenu(bar, language.text(L"MenuEdit", L"編集(&E)"));
    item(edit, Undo, language.text(L"MenuUndo", L"元に戻す(&U)\tCtrl+Z"));
    item(edit, Redo, language.text(L"MenuRedo", L"やり直し(&R)\tCtrl+Y"));
    separator(edit);
    item(edit, Cut, language.text(L"MenuCut", L"切り取り(&T)\tCtrl+X"));
    item(edit, Copy, language.text(L"MenuCopy", L"コピー(&C)\tCtrl+C"));
    item(edit, Paste, language.text(L"MenuPaste", L"貼り付け(&P)\tCtrl+V"));
    item(edit, Delete, language.text(L"MenuDelete", L"削除(&D)\tDelete"));
    item(edit, SelectAll, language.text(L"MenuSelectAll", L"すべて選択(&A)\tCtrl+A"));
    item(edit, SelectRectangle, language.text(L"MenuSelectRectangle", L"矩形選択(&B)\tCtrl+B"));
    item(edit, PasteBlock, language.text(L"MenuPasteBlock", L"矩形貼り付け(&K)\tCtrl+K"));
    HMENU lines = submenu(edit, language.text(L"MenuLineOperations", L"行の操作(&L)"));
    item(lines, CopyLine, language.text(L"MenuCopyLine", L"行をコピー"));
    item(lines, CutLine, language.text(L"MenuCutLine", L"行を切り取り"));
    item(lines, DeleteLine, language.text(L"MenuDeleteLine", L"行を削除\tCtrl+Enter"));
    item(lines, DuplicateLine, language.text(L"MenuDuplicateLine", L"行を複製"));

    HMENU findMenu = submenu(bar, language.text(L"MenuSearch", L"検索(&S)"));
    item(findMenu, Search, language.text(L"MenuFind", L"検索(&F)…\tCtrl+F"));
    item(findMenu, Replace, language.text(L"MenuReplace", L"置換(&R)…\tCtrl+R"));
    item(findMenu, Next, language.text(L"MenuNext", L"次を検索(&N)\tF3"));
    item(findMenu, Prior, language.text(L"MenuPrior", L"前を検索(&P)\tShift+F3"));
    separator(findMenu);
    item(findMenu, GoLine, language.text(L"MenuGoLine", L"指定行へ移動(&G)…\tCtrl+G / Ctrl+J"));
    item(findMenu, MatchBracket, language.text(L"MenuMatchBracket", L"対応する括弧へ移動(&B)\tCtrl+["));

    HMENU convert = submenu(edit, language.text(L"MenuConvert", L"変換(&V)"));
    item(convert, Indent, language.text(L"MenuIndent", L"タブインデント\tCtrl+I"));
    item(convert, Unindent, language.text(L"MenuUnindent", L"タブ逆インデント\tShift+Tab"));
    item(convert, SpaceIndent, language.text(L"MenuSpaceIndent", L"空白インデント\tCtrl+Shift+I"));
    item(convert, SpaceUnindent, language.text(L"MenuSpaceUnindent", L"空白逆インデント\tCtrl+Shift+U"));
    separator(convert);
    item(convert, Lower, language.text(L"MenuLower", L"小文字に変換\tCtrl+L"));
    item(convert, Upper, language.text(L"MenuUpper", L"大文字に変換\tCtrl+Shift+L"));
    item(convert, HalfWidth, language.text(L"MenuHalfWidth", L"半角に変換"));
    item(convert, FullWidth, language.text(L"MenuFullWidth", L"全角に変換\tCtrl+Shift+G"));
    separator(edit);
    item(edit, Reload, language.text(L"MenuRefresh", L"更新(&E)\tF5"));

    HMENU view = submenu(bar, language.text(L"MenuView", L"表示(&V)"));
    HMENU zoomMenu = submenu(view, language.text(L"MenuZoom", L"ズーム(&Z)"));
    item(zoomMenu, ZoomIn, language.text(L"MenuZoomIn", L"拡大(&I)\tCtrl++"));
    item(zoomMenu, ZoomOut, language.text(L"MenuZoomOut", L"縮小(&O)\tCtrl+-"));
    item(zoomMenu, ZoomReset, language.text(L"MenuZoomReset", L"既定の倍率に戻す(&R)\tCtrl+0"));
    separator(zoomMenu);
    item(zoomMenu, ZoomSettings, language.text(L"MenuZoomSettings", L"既定の倍率を変更(&D)…"));
    separator(view);
    item(view, ToggleRuler, language.text(L"MenuToggleRuler", L"桁ルーラー(&R)"));
    item(view, ToggleNumbers, language.text(L"MenuToggleNumbers", L"行番号(&L)"));
    item(view, ToggleCurrent, language.text(L"MenuToggleCurrent", L"現在行を強調(&H)"));
    HMENU marks = submenu(view, language.text(L"MenuMarks", L"編集記号(&M)"));
    item(marks, ToggleSpaces, language.text(L"MenuToggleSpaces", L"半角空白"));
    item(marks, ToggleFullSpaces, language.text(L"MenuToggleFullSpaces", L"全角空白"));
    item(marks, ToggleTabs, language.text(L"MenuToggleTabs", L"タブ"));
    item(marks, ToggleEol, language.text(L"MenuToggleEol", L"改行"));
    item(marks, ToggleEof, L"EOF");
    separator(view);
    const auto wrapLabel = language.format(L"MenuToggleWrap", L"{1} 桁で折り返す(&W)\tCtrl+Shift+W", {std::to_wstring(wrapColumns)});
    item(view, ToggleWrap, wrapLabel.c_str());
    item(view, ToggleWindowWrap, language.text(L"MenuWrapWindow", L"画面右端で折り返す(&E)"));
    HMENU wrapMenu = submenu(view, language.text(L"MenuWrapColumns", L"折り返し桁数(&B)"));
    for (UINT i = 0; i < _countof(wrapPresets); ++i) {
        const auto label = language.format(L"MenuColumnCount", L"{1} 桁", {std::to_wstring(wrapPresets[i])});
        item(wrapMenu, Wrap80 + i, label.c_str());
    }
    separator(wrapMenu);
    item(wrapMenu, WrapCustom, language.text(L"MenuWrapCustom", L"桁数を指定(&S)…"));
    separator(view);
    HMENU tabsMenu = submenu(view, language.text(L"MenuTabWidth", L"タブ幅(&T)"));
    item(tabsMenu, Tab4, language.text(L"MenuTab4", L"4 桁"));
    item(tabsMenu, Tab8, language.text(L"MenuTab8", L"8 桁"));
    HMENU themes = submenu(view, language.text(L"MenuTheme", L"テーマ(&C)"));
    item(themes, Light, language.text(L"MenuLight", L"ライト"));
    item(themes, Dark, language.text(L"MenuDark", L"ダーク"));
    item(themes, Blue, language.text(L"MenuBlue", L"ダークブルー"));
    item(view, ToggleIndent, language.text(L"MenuToggleIndent", L"オートインデント(&I)"));
    item(view, Topmost, language.text(L"MenuTopmost", L"常に手前に表示(&A)"));
    item(view, FileSize, language.text(L"MenuFileSize", L"テキストサイズ\tF4"));
    separator(view);
    item(view, Options, language.text(L"MenuOptions", L"オプション(&O)…"));

    HMENU settings = submenu(bar, language.text(L"MenuSettings", L"設定(&O)"));
    item(settings, Font, language.text(L"MenuFont", L"本文のフォント(&T)…"));
    item(settings, LineNumberFont, language.text(L"MenuLineNumberFont", L"行番号のフォント(&L)…"));
    item(settings, RulerFont, language.text(L"MenuRulerFont", L"桁ルーラーのフォント(&R)…"));
    item(settings, ZoomSettings, language.text(L"MenuZoomSettings", L"既定の倍率を変更(&D)…"));

    separator(settings);
    HMENU languages = submenu(settings, language.text(L"MenuDisplayLanguage", L"表示言語(&G)"));
    item(languages, ChooseLanguage, language.text(L"MenuChooseLanguage", L"言語ファイルを選択(&L)…"));
    item(languages, DefaultLanguage, language.text(L"MenuDefaultLanguage", L"日本語（既定）(&J)"));

    HMENU help = submenu(bar, language.text(L"MenuHelp", L"ヘルプ(&H)"));
    item(help, About, language.text(L"MenuAbout", L"TPadLike について(&A)"));
    const HMENU old = GetMenu(main);
    if (SetMenu(main, bar)) {
        recentMenu = recent;
        if (old) DestroyMenu(old);
    } else {
        DestroyMenu(bar);
    }
}

void App::menuState(HMENU popup) {
    if (popup == recentMenu) {
        while (GetMenuItemCount(popup) > 0) DeleteMenu(popup, 0, MF_BYPOSITION);
        const auto paths = recent();
        for (size_t i = 0; i < paths.size(); ++i) {
            const auto label = L"&" + std::to_wstring((i + 1) % 10) + L"  " + escapeMenu(paths[i]);
            item(popup, RecentFirst + static_cast<UINT>(i), label.c_str());
        }
        if (paths.empty()) AppendMenuW(popup, MF_STRING | MF_GRAYED, RecentFirst, language.text(L"NoRecentFiles", L"履歴なし"));
        return;
    }
    auto check = [&](UINT command, bool on) { CheckMenuItem(popup, command, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED)); };
    auto enable = [&](UINT command, bool on) { EnableMenuItem(popup, command, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED)); };
    check(ReadOnly, readOnly); check(SelectRectangle, block.active); check(ToggleRuler, ruler); check(ToggleNumbers, numbers);
    check(ToggleSpaces, spaces); check(ToggleFullSpaces, fullSpaces); check(ToggleTabs, tabs); check(ToggleEol, eol);
    check(ToggleEof, eof); check(ToggleCurrent, current); check(ToggleIndent, autoIndent); check(Topmost, topmost);
    check(DefaultLanguage, language.isDefault());
    if (GetMenuState(popup, ToggleWrap, MF_BYCOMMAND) != static_cast<UINT>(-1)) {
        const auto label = language.format(L"MenuToggleWrap", L"{1} 桁で折り返す(&W)\tCtrl+Shift+W", {std::to_wstring(wrapColumns)});
        ModifyMenuW(popup, ToggleWrap, MF_BYCOMMAND | MF_STRING, ToggleWrap, label.c_str());
    }
    check(ToggleWrap, wrapMode == WrapMode::Columns);
    check(ToggleWindowWrap, wrapMode == WrapMode::Window);
    for (UINT i = 0; i < _countof(wrapPresets); ++i) check(Wrap80 + i, wrapColumns == wrapPresets[i]);
    check(Tab4, tab == 4); check(Tab8, tab == 8);
    check(Light, theme == 0); check(Dark, theme == 1); check(Blue, theme == 2);
    // The current value goes after a tab, where a shortcut would be; none of these items has one.
    // A submenu is known by the command of its first item.
    auto value = [&](bool parent, UINT command, View current) {
        for (int i = 0, count = GetMenuItemCount(popup); i < count; ++i) {
            const HMENU child = GetSubMenu(popup, i);
            if (!child == parent || GetMenuItemID(child ? child : popup, child ? 0 : i) != command) continue;
            wchar_t title[256];
            std::wstring label(title, GetMenuStringW(popup, i, title, _countof(title), MF_BYPOSITION));
            label.resize(std::min(label.find(L'\t'), label.size()));
            label.append(1, L'\t').append(escapeMenu(current));
            MENUITEMINFOW info{sizeof(info)};
            info.fMask = MIIM_STRING;
            info.dwTypeData = label.data();
            SetMenuItemInfoW(popup, i, TRUE, &info);
        }
    };
    const auto* encoding = doc.encoding == Encoding::Auto ? language.text(L"AutoEncoding", encodingNames[0]) :
        encodingNames[static_cast<int>(doc.encoding)];
    value(true, ReloadUtf8, encoding);
    value(false, SaveFormat, std::wstring(encoding) + L" / " + newlineNames[static_cast<int>(doc.newline)]);
    value(true, ZoomIn, std::to_wstring(zoom) + L"%");
    value(false, ZoomSettings, std::to_wstring(defaultZoom) + L"%");
    value(true, Wrap80, language.format(L"MenuColumnCount", L"{1} 桁", {std::to_wstring(wrapColumns)}));
    value(true, Tab4, tab == 8 ? language.text(L"MenuTab8", L"8 桁") : language.text(L"MenuTab4", L"4 桁"));
    value(true, Light, theme == 0 ? language.text(L"MenuLight", L"ライト") : theme == 1 ? language.text(L"MenuDark", L"ダーク") :
        language.text(L"MenuBlue", L"ダークブルー"));
    value(false, Font, fontLabel(textFont.spec));
    value(false, LineNumberFont, fontLabel(lineNumberFont.spec));
    value(false, RulerFont, fontLabel(rulerFont.spec));
    value(true, ChooseLanguage, languageFile.empty() ? View(L"日本語") : View(languageFile).substr(folder(languageFile).size()));
    enable(Undo, !readOnly && doc.canUndo()); enable(Redo, !readOnly && doc.canRedo());
    enable(ZoomIn, zoom < maxZoom); enable(ZoomOut, zoom > minZoom);
    enable(Reload, !path.empty()); enable(ReloadUtf8, !path.empty()); enable(ReloadBom, !path.empty()); enable(Reload932, !path.empty()); enable(ReloadUtf16, !path.empty());
    const bool hasSelection = selected() || (block.active && block.left() != block.right());
    enable(Copy, hasSelection); enable(Cut, hasSelection && !readOnly);
    const bool clipboard = IsClipboardFormatAvailable(CF_UNICODETEXT) != 0;
    enable(Paste, !readOnly && clipboard); enable(PasteBlock, !readOnly && clipboard);
}

void App::context(POINT screen) {
    if (screen.x == -1 && screen.y == -1) {
        const Point p = activeDisplayPosition();
        const int x = origin() + int((int64_t(p.col) - scrollX) * cell);
        const int y = rulerHeight + int((int64_t(p.row) - scrollY + 1) * lineHeight);
        screen = {std::clamp(x, origin(), std::max(origin(), int(area.right) - 1)),
            std::clamp(y, rulerHeight, std::max(rulerHeight, int(area.bottom) - 1))};
        ClientToScreen(main, &screen);
    } else {
        POINT local = screen;
        ScreenToClient(main, &local);
        if (local.y >= rulerHeight && local.y < area.bottom) {
            const Point p = hit(local);
            const auto line = displayLine(p.row);
            const auto col = line.column + p.col;
            const Pos at = displayOffset(p);
            const bool inside = block.active ? line.row >= block.top() && line.row <= block.bottom() && col >= block.left() && col <= block.right()
                : selected() && at >= lo() && at <= hi();
            if (!inside) { block = {}; anchor = caret = placeOnDisplay(p); refresh(false); }
        }
    }
    HMENU popup = CreatePopupMenu();
    item(popup, Cut, language.text(L"ContextCut", L"切り取り")); item(popup, Copy, language.text(L"ContextCopy", L"コピー")); item(popup, Paste, language.text(L"ContextPaste", L"貼り付け"));
    separator(popup);
    item(popup, OpenUrl, language.text(L"ContextOpenUrl", L"URL を開く")); item(popup, Tag, language.text(L"ContextTag", L"ファイル名と行番号へ移動"));
    menuState(popup);
    const UINT selectedCommand = TrackPopupMenu(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, main, nullptr);
    DestroyMenu(popup);
    if (selectedCommand) command(selectedCommand);
}

void App::note(std::wstring message) { statusNote = std::move(message); refresh(); }

void App::alert(const wchar_t* message) { MessageBoxW(main, message, L"TPadLike", MB_OK | MB_ICONWARNING); }

bool App::confirm() {
    if (!doc.dirty()) return true;
    const int reply = MessageBoxW(main, language.text(L"ConfirmSaveChanges", L"編集内容を保存しますか？"), L"TPadLike", MB_YESNOCANCEL | MB_ICONQUESTION);
    return reply == IDNO || (reply == IDYES && save());
}

std::wstring App::choosePath(bool saving) {
    wchar_t name[32768]{};
    const auto slash = path.find_last_of(L"\\/");
    if (saving && !path.empty()) wcsncpy_s(name, path.c_str() + (slash == std::wstring::npos ? 0 : slash + 1), _TRUNCATE);
    const auto directory = folder(path);
    std::wstring filter;
    appendFilter(filter, language.text(L"TextFiles", L"テキスト ファイル (*.txt)"), L"*.txt");
    appendFilter(filter, language.text(L"AllFiles", L"すべてのファイル (*.*)"), L"*.*");
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = main;
    dialog.lpstrFilter = filter.c_str();
    dialog.nFilterIndex = 1;
    dialog.lpstrFile = name;
    dialog.nMaxFile = _countof(name);
    dialog.lpstrInitialDir = directory.empty() ? nullptr : directory.c_str();
    dialog.lpstrDefExt = saving ? L"txt" : nullptr;
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY |
        (saving ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    const BOOL result = saving ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
    return result ? name : L"";
}

std::wstring systemMessage(DWORD code) {
    if (!code) return {};
    wchar_t* text = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring message(text ? text : L"", length);
    if (text) LocalFree(text);
    while (!message.empty() && (message.back() == L'\r' || message.back() == L'\n' || message.back() == L' ')) message.pop_back();
    return message.empty() ? app.language.format(L"SystemErrorCode", L"エラー コード {1}", {std::to_wstring(code)}) : message;
}

std::wstring openError(const Failure& failure) {
    switch (failure.reason) {
    case Reason::TooLarge: return app.language.text(L"OpenTooLarge", L"ファイルが大きすぎるため開けません(2GB まで)。");
    case Reason::Utf16: return app.language.text(L"OpenUtf16",
        L"UTF-16 のファイルは BOM 付き UTF-16 LE だけに対応しています。自動判別か UTF-16 LE を指定して開いてください。");
    case Reason::Invalid: return app.language.text(L"OpenInvalidEncoding", L"指定した文字コードで読み込めませんでした。");
    default: {
        const auto detail = systemMessage(failure.code);
        return app.language.text(L"OpenFailed", L"ファイルを開けませんでした。") + (detail.empty() ? L"" : L"\n\n" + detail);
    }
    }
}

std::wstring saveError(const Failure& failure, Encoding encoding) {
    if (failure.reason == Reason::Unmappable)
        return app.language.format(L"SaveUnmappable", L"{1} で表せない文字があるため保存できませんでした。該当する文字を選択しています。",
            {encodingNames[static_cast<int>(encoding)]});
    const auto detail = systemMessage(failure.code);
    std::wstring message = app.language.text(L"SaveFailed", L"ファイルを保存できませんでした。");
    if (!detail.empty()) message += L"\n\n" + detail;
    if (!failure.kept.empty())
        message += L"\n\n" + app.language.format(L"SaveRecoveryFile", L"保存しようとした内容を次のファイルに残しました:\n{1}", {failure.kept});
    return message;
}

bool App::save(bool as, const Format* format) {
    std::wstring destination = as || path.empty() ? choosePath(true) : path;
    if (destination.empty()) return false;
    if (!path.empty() && CompareStringOrdinal(destination.c_str(), -1, path.c_str(), -1, TRUE) == CSTR_EQUAL) {
        checkDisk();
        if (disk == Disk::Changed) {
            const auto choice = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_CONFLICT), main, conflictDialog, 0);
            if (choice == IDC_RELOAD) reload();
            if (choice != IDC_OVERWRITE) return false;
        }
    }
    if (doc.substituted() && MessageBoxW(main, language.text(L"ConfirmSaveSubstituted",
        L"この文書は不正なバイト列を置換文字に置き換えて読み込んだものです。"
        L"保存すると元の不正なバイト列は失われます。保存しますか？"), L"TPadLike", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
        return false;
    const Encoding encoding = format ? format->encoding : doc.encoding;
    const Newline newline = format ? format->newline : doc.newline;
    Failure failure;
    if (!doc.save(destination.c_str(), encoding, newline, &failure)) {
        if (failure.reason == Reason::Unmappable && failure.offset < doc.length()) {
            block = {};
            anchor = failure.offset;
            caret = step(doc.text(), failure.offset);
            desired = trailingWrap = absent;
            refresh();
        }
        alert(saveError(failure, encoding).c_str());
        return false;
    }
    if (doc.newline != newline) {
        const Pos row = doc.rowAt(caret);
        const Pos column = position(caret).col;
        doc.convertNewlines(newline);
        caret = anchor = offset({row, column});
        block = {};
    }
    doc.encoding = encoding;
    doc.markSaved();
    disk = Disk::Same;
    std::wstring message = language.text(L"Saved", L"保存しました。");
    if (path != destination) {
        path = std::move(destination);
        follow();
        const auto problem = applyProfile();
        if (!problem.empty()) message.append(L" ").append(problem);
        refresh();
    }
    refreshTitle();
    note(std::move(message));
    addRecent(path);
    return true;
}

bool App::open(const std::wstring& name, Encoding encoding, bool check) {
    if (name.empty() || (check && !confirm())) return false;
    std::wstring filename = absolute(name);
    Failure failure;
    if (!doc.load(filename.c_str(), encoding, false, &failure)) {
        if (failure.reason != Reason::Invalid || MessageBoxW(main, language.text(L"ConfirmOpenLossy",
            L"指定した文字コードとして不正なバイト列があります。\n\n"
            L"不正なバイト列を置換文字に置き換えて読み取り専用で開きますか？"), L"TPadLike", MB_YESNO | MB_ICONWARNING) != IDYES) {
            if (failure.reason != Reason::Invalid) alert(openError(failure).c_str());
            return false;
        }
        if (!doc.load(filename.c_str(), encoding, true, &failure)) { alert(openError(failure).c_str()); return false; }
    }
    path = std::move(filename);
    follow();
    const DWORD attributes = GetFileAttributesW(path.c_str());
    readOnly = doc.substituted() || (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY));
    std::wstring notice = applyProfile();
    resetView();
    auto add = [&](const std::wstring& text) {
        if (!notice.empty()) notice += L' ';
        notice += text;
    };
    if (doc.substituted()) add(language.text(L"OpenedLossy", L"不正なバイト列を置換文字に置き換えて読み取り専用で開きました。"));
    if (doc.unifiedNewlines()) {
        add(language.format(L"NewlinesUnified", L"改行コードが混在していたため {1} に統一しました。",
            {newlineNames[static_cast<int>(doc.newline)]}));
    }
    if (!notice.empty()) note(std::move(notice));
    addRecent(path);
    return true;
}

bool App::reload(Encoding encoding) {
    const Point at = position(caret);
    const Pos top = scrollY, left = scrollX;
    const auto filename = path;
    if (filename.empty() || !open(filename, encoding, false)) return false;
    caret = anchor = offset({std::min(at.row, doc.rows() - 1), at.col});
    scrollY = top;
    scrollX = left;
    if (statusNote.empty()) statusNote = language.text(L"Reloaded", L"読み込み直しました。");
    refresh(false);
    return true;
}

void App::unfollow() {
    // Waits for a callback that is running to return; the callback only posts a message.
    if (watchWait) UnregisterWaitEx(std::exchange(watchWait, nullptr), INVALID_HANDLE_VALUE);
    if (watch != INVALID_HANDLE_VALUE) FindCloseChangeNotification(std::exchange(watch, INVALID_HANDLE_VALUE));
}

void App::follow() {
    unfollow();
    disk = Disk::Same;
    if (!main || path.empty()) return;
    // A watch keeps its volume in use, which would stop removable media from being ejected, so only fixed
    // drives are watched. Files elsewhere are examined when the window is activated and when they are saved.
    wchar_t root[MAX_PATH + 1];
    if (!GetVolumePathNameW(path.c_str(), root, _countof(root)) || GetDriveTypeW(root) != DRIVE_FIXED) return;
    watch = FindFirstChangeNotificationW(folder(path).c_str(), FALSE,
        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
    if (watch == INVALID_HANDLE_VALUE) return;
    if (!RegisterWaitForSingleObject(&watchWait, watch, folderSignalled, watch, INFINITE, WT_EXECUTEONLYONCE)) {
        watchWait = nullptr;
        unfollow();
    }
}

void App::awaitChange() {
    if (watch == INVALID_HANDLE_VALUE) return;
    if (watchWait) UnregisterWaitEx(std::exchange(watchWait, nullptr), INVALID_HANDLE_VALUE);
    // FindNextChangeNotification fails once the folder itself is gone; closing the watch then lets go of it.
    if (!FindNextChangeNotification(watch) ||
        !RegisterWaitForSingleObject(&watchWait, watch, folderSignalled, watch, INFINITE, WT_EXECUTEONLYONCE)) {
        watchWait = nullptr;
        unfollow();
    }
}

void App::checkDisk() {
    if (path.empty()) return;
    Stamp now;
    if (!stampOf(path.c_str(), now)) return;
    const Disk state = !now.exists ? Disk::Missing : now == doc.stamp() ? Disk::Same : Disk::Changed;
    if (state == disk) return;
    disk = state;
    refreshTitle();
    if (state == Disk::Changed)
        note(language.text(L"ChangedOutside", L"他のプログラムがこのファイルを変更しました。F5 で読み込み直せます。"));
    else if (state == Disk::Missing)
        note(language.text(L"MissingOutside", L"このファイルは削除されたか、移動されました。"));
}

void App::spawn(const std::wstring& name) {
    std::wstring args = quote(exe);
    if (!name.empty()) args += L" " + quote(name);
    STARTUPINFOW start{sizeof(start)};
    PROCESS_INFORMATION proc{};
    if (!CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &proc)) {
        alert(language.text(L"NewWindowFailed", L"新しいウィンドウを起動できませんでした。"));
        return;
    }
    CloseHandle(proc.hThread);
    CloseHandle(proc.hProcess);
}

void App::drop(HDROP handle) {
    struct FinishDrop { HDROP handle; ~FinishDrop() { DragFinish(handle); } } finish{handle};
    const UINT count = DragQueryFileW(handle, UINT32_MAX, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        const UINT length = DragQueryFileW(handle, i, nullptr, 0);
        std::wstring name(length + 1, L'\0');
        name.resize(DragQueryFileW(handle, i, name.data(), length + 1));
        if (name.empty()) continue;
        if (i == 0) { if (!open(name)) break; }
        else spawn(name);
    }
}

std::vector<std::wstring> App::recent() {
    const Ini settings(ini);
    std::vector<std::wstring> paths;
    for (unsigned i = 0; i < recentCount; ++i) {
        auto file = settings.text(L"Recent", std::to_wstring(i + 1));
        if (!file.empty()) paths.push_back(std::move(file));
    }
    return paths;
}

void App::addRecent(const std::wstring& name) {
    // Locked across the read and the write.
    Ini settings(ini);
    auto paths = recent();
    std::erase_if(paths, [&](const std::wstring& original) {
        return CompareStringOrdinal(name.c_str(), -1, original.c_str(), -1, TRUE) == CSTR_EQUAL;
    });
    paths.insert(paths.begin(), name);
    std::vector<Ini::Entry> entries;
    for (size_t i = 0; i < std::min<size_t>(recentCount, paths.size()); ++i)
        entries.emplace_back(std::to_wstring(i + 1), paths[i]);
    settings.replace(L"Recent", entries);
    settings.save();
}

INT_PTR CALLBACK searchDialog(HWND hwnd, UINT msg, WPARAM w, LPARAM) {
    try {
        if (msg == WM_INITDIALOG) {
            SendDlgItemMessageW(hwnd, IDC_QUERY, EM_SETLIMITTEXT, 32767, 0);
            SendDlgItemMessageW(hwnd, IDC_REPLACEMENT, EM_SETLIMITTEXT, 32767, 0);
            SetDlgItemTextW(hwnd, IDC_QUERY, app.query.c_str());
            SetDlgItemTextW(hwnd, IDC_REPLACEMENT, app.replacement.c_str());
            CheckDlgButton(hwnd, IDC_CASE, app.matchCase ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(hwnd, IDC_ESCAPES, app.searchEscapes ? BST_CHECKED : BST_UNCHECKED);
            CheckRadioButton(hwnd, IDC_SEARCH_UP, IDC_SEARCH_DOWN, app.searchReverse ? IDC_SEARCH_UP : IDC_SEARCH_DOWN);
            return TRUE;
        }
        if (msg == WM_DESTROY) { app.search = nullptr; return FALSE; }
        if (msg == WM_CLOSE) { DestroyWindow(hwnd); return TRUE; }
        if (msg != WM_COMMAND) return FALSE;
        const UINT id = LOWORD(w);
        if (id == IDCANCEL) { DestroyWindow(hwnd); return TRUE; }
        if (id == IDC_CASE) {
            app.matchCase = IsDlgButtonChecked(hwnd, IDC_CASE) == BST_CHECKED;
            app.setting(L"MatchCase", app.matchCase);
            return TRUE;
        }
        if (id == IDC_ESCAPES) {
            app.searchEscapes = IsDlgButtonChecked(hwnd, IDC_ESCAPES) == BST_CHECKED;
            app.setting(L"SearchEscapes", app.searchEscapes);
            return TRUE;
        }
        if (id == IDC_SEARCH_UP || id == IDC_SEARCH_DOWN) {
            app.searchReverse = id == IDC_SEARCH_UP;
            app.setting(L"SearchUp", app.searchReverse);
            return TRUE;
        }
        if (id == IDOK || id == IDC_FIND_UP || id == IDC_FIND_DOWN || id == IDC_ONE || id == IDC_ALL) {
            app.query = field(hwnd, IDC_QUERY);
            app.replacement = field(hwnd, IDC_REPLACEMENT);
            const bool reverse = id == IDC_FIND_UP || (id != IDC_FIND_DOWN && app.searchReverse);
            app.find(reverse, id == IDC_ONE, id == IDC_ALL);
            return TRUE;
        }
    } catch (const std::bad_alloc&) { app.alert(app.language.text(L"ReplaceOutOfMemory", L"置換に必要なメモリを確保できませんでした。")); }
    catch (const std::length_error&) { app.alert(app.language.text(L"ReplacementTooLarge", L"置換結果が編集できるサイズを超えています。")); }
    catch (const std::exception&) { app.alert(app.language.text(L"OperationFailed", L"操作を完了できませんでした。")); }
    return FALSE;
}

void App::showSearch(bool replacing) {
    if (!block.active && selected() && hi() - lo() <= 2000) {
        const View selection = doc.text().substr(lo(), hi() - lo());
        if (selection.find(L'\0') == View::npos && (searchEscapes || selection.find_first_of(L"\r\n") == View::npos)) {
            query.clear();
            if (!searchEscapes) {
                query.assign(selection);
            } else {
                for (size_t i = 0; i < selection.size(); ++i) {
                    const wchar_t c = selection[i];
                    if (c == L'\r' || c == L'\n') {
                        if (c == L'\r' && i + 1 < selection.size() && selection[i + 1] == L'\n') ++i;
                        query += L"\\n";
                    } else if (c == L'\t') query += L"\\t";
                    else if (c == L'\\') query += L"\\\\";
                    else query += c;
                }
            }
            if (search) SetDlgItemTextW(search, IDC_QUERY, query.c_str());
        }
    }
    if (!search) search = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_SEARCH), main, searchDialog, 0);
    if (!search) return;
    searchReplacing = replacing;
    localizeSearch();
    SetDlgItemTextW(search, IDC_MATCHES, L"");
    ShowWindow(search, SW_SHOW);
    SetActiveWindow(search);
    HWND control = GetDlgItem(search, IDC_QUERY);
    SetFocus(control);
    SendMessageW(control, EM_SETSEL, 0, -1);
}

void App::localizeSearch() {
    SetWindowTextW(search, searchReplacing ? language.text(L"ReplaceTitle", L"置換 — TPadLike") :
        language.text(L"FindTitle", L"検索 — TPadLike"));
    SetDlgItemTextW(search, IDC_QUERY_LABEL, language.text(L"FindLabel", L"検索(&F)"));
    SetDlgItemTextW(search, IDC_REPLACEMENT_LABEL, language.text(L"ReplaceLabel", L"置換(&R)"));
    SetDlgItemTextW(search, IDC_CASE, language.text(L"MatchCaseLabel", L"大文字と小文字を区別(&C)"));
    SetDlgItemTextW(search, IDC_SEARCH_OPTIONS, language.text(L"SearchOptions", L"オプション"));
    SetDlgItemTextW(search, IDC_ESCAPES, language.text(L"SearchEscapesLabel", L"\\n=改行  \\t=タブ  \\\\=\\(&E)"));
    SetDlgItemTextW(search, IDC_SEARCH_DIRECTION, language.text(L"SearchDirection", L"検索方向"));
    SetDlgItemTextW(search, IDC_SEARCH_UP, language.text(L"SearchUp", L"上へ(&U)"));
    SetDlgItemTextW(search, IDC_SEARCH_DOWN, language.text(L"SearchDown", L"下へ(&D)"));
    SetDlgItemTextW(search, IDOK, language.text(L"FindNextButton", L"次を検索(&N)"));
    SetDlgItemTextW(search, IDC_ONE, language.text(L"ReplaceNextButton", L"連続置換(&X)"));
    SetDlgItemTextW(search, IDC_ALL, language.text(L"ReplaceAllButton", L"すべて置換(&A)"));
    SetDlgItemTextW(search, IDCANCEL, language.text(L"CloseButton", L"閉じる"));
}

void App::openUrl() {
    const Pos row = doc.rowAt(caret);
    const View line = doc.line(row);
    const Pos column = caret - doc.start(row);
    auto boundary = [](wchar_t c) { return iswspace(c) || c == L'"' || c == L'<' || c == L'>' || c == L'「' || c == L'」'; };
    for (size_t last = 0; last < line.size();) {
        const size_t start = line.find(L"http", last);
        if (start == View::npos || start > column) break;
        const View tail = line.substr(start);
        if (!tail.starts_with(L"http://") && !tail.starts_with(L"https://")) { last = start + 4; continue; }
        size_t end = start;
        while (end < line.size() && !boundary(line[end])) ++end;
        if (column <= end) {
            while (end > start && (line[end - 1] == L'.' || line[end - 1] == L',' || line[end - 1] == L'。')) --end;
            const std::wstring url(line.substr(start, end - start));
            if (reinterpret_cast<INT_PTR>(ShellExecuteW(main, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
                alert(language.text(L"OpenUrlFailed", L"URL を開けませんでした。"));
            return;
        }
        last = end;
    }
    note(language.text(L"NoUrl", L"カーソルの位置に URL がありません。"));
}

void App::tagJump() {
    View line = doc.line(doc.rowAt(caret));
    const size_t end = line.find(L"):");
    const size_t start = end == View::npos ? View::npos : line.rfind(L'(', end);
    if (start != View::npos && start && end > start + 1) {
        const std::wstring value(line.substr(start + 1, end - start - 1));
        wchar_t* tail = nullptr;
        const unsigned long row = wcstoul(value.c_str(), &tail, 10);
        if (row && tail == value.data() + value.size()) {
            View filename = line.substr(0, start);
            while (!filename.empty() && iswspace(filename.front())) filename.remove_prefix(1);
            while (!filename.empty() && iswspace(filename.back())) filename.remove_suffix(1);
            if (filename.size() > 1 && filename.front() == L'"' && filename.back() == L'"') {
                filename.remove_prefix(1); filename.remove_suffix(1);
            }
            const bool qualified = filename.starts_with(L'\\') || filename.starts_with(L'/') || (filename.size() > 1 && filename[1] == L':');
            const auto target = (qualified ? L"" : folder(path)) + std::wstring(filename);
            if (open(target)) jump(row - 1);
            return;
        }
    }
    note(language.text(L"NoFileAndLine", L"ファイル名(行番号): の形式が見つかりません。"));
}

void App::command(UINT id) {
    if (id >= RecentFirst && id < RecentFirst + recentCount) {
        const auto paths = recent();
        if (id - RecentFirst < paths.size()) open(paths[id - RecentFirst]);
        return;
    }
    auto toggle = [&](bool& value, const wchar_t* name) { value = !value; setting(name, value); refresh(); };
    switch (id) {
    case New: spawn(); break;
    case Open: open(choosePath(false)); break;
    case Save: save(); break;
    case SaveAs: save(true); break;
    case SaveFormat: {
        Format format{doc.encoding, doc.newline};
        if (DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_FORMAT), main, formatDialog, reinterpret_cast<LPARAM>(&format)) == IDOK)
            save(true, &format);
        break;
    }
    case Reload: case ReloadUtf8: case ReloadBom: case Reload932: case ReloadUtf16:
        if (!path.empty()) {
            const auto mode = id == Reload ? Encoding::Auto : id == ReloadUtf8 ? Encoding::Utf8 : id == ReloadBom ? Encoding::Bom :
                id == Reload932 ? Encoding::Cp932 : Encoding::Utf16Le;
            if (!doc.dirty() || MessageBoxW(main, language.text(L"ConfirmReload", L"編集内容を破棄して読み込み直しますか？"),
                L"TPadLike", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES) reload(mode);
        }
        break;
    case Close: SendMessageW(main, WM_CLOSE, 0, 0); break;
    case SaveClose: if (save()) DestroyWindow(main); break;
    case ReadOnly: readOnly = !readOnly; refreshTitle(); refresh(); break;
    case Undo: case Redo:
        if (mutableText()) {
            const Pos after = id == Undo ? doc.undo() : doc.redo();
            if (after != absent) { caret = anchor = after; block = {}; desired = absent; statusNote.clear(); refreshTitle(); refresh(); }
        }
        break;
    case Cut: case Copy: case CopyLine: case CutLine: copy(id == Cut || id == CutLine, id == CopyLine || id == CutLine); break;
    case Paste: case PasteBlock: paste(id == PasteBlock); break;
    case Delete: remove(false); break;
    case SelectAll: block = {}; anchor = 0; caret = doc.length(); desired = absent; refresh(); break;
    case SelectRectangle:
        if (block.active) { block = {}; anchor = caret; }
        else block = {true, position(anchor), position(caret)};
        refresh();
        break;
    case DeleteLine: case DuplicateLine:
        if (mutableText()) {
            const Pos row = doc.rowAt(caret), start = doc.start(row), end = doc.start(row + 1);
            if (id == DeleteLine) {
                const Pos begin = row + 1 == doc.rows() && row ? doc.end(row - 1) : start;
                if (end > begin) replaceRange(begin, end - begin, {});
            } else {
                std::wstring line(doc.text().substr(start, end - start));
                if (row + 1 == doc.rows()) line.insert(0, doc.eol());
                replaceRange(end, 0, std::move(line));
            }
        }
        break;
    case Indent: case Unindent: case SpaceIndent: case SpaceUnindent: case Lower: case Upper: case HalfWidth: case FullWidth: transform(id); break;
    case Search: case Replace: showSearch(id == Replace); break;
    case Next: case Prior:
        if (search) SendMessageW(search, WM_COMMAND, id == Prior ? IDC_FIND_UP : IDC_FIND_DOWN, 0);
        else if (query.empty()) showSearch(false);
        else find(id == Prior, false, false);
        break;
    case GoLine: {
        const INT_PTR row = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_LINE), main, lineDialog, 0);
        if (row > 0) jump(static_cast<Pos>(row - 1));
        break;
    }
    case MatchBracket: matchBracket(); break;
    case ZoomIn: setZoom(zoom + zoomStep); break;
    case ZoomOut: setZoom(zoom - zoomStep); break;
    case ZoomReset: setZoom(defaultZoom); break;
    case ZoomSettings: case Options: showOptions(id == ZoomSettings); break;
    case ToggleWrap: case ToggleWindowWrap: {
        const auto mode = id == ToggleWrap ? WrapMode::Columns : WrapMode::Window;
        wrapMode = wrapMode == mode ? WrapMode::Off : mode;
        widest = 0;
        setting(wrapModeSetting, static_cast<int>(wrapMode));
        refresh();
        break;
    }
    case Wrap80: case Wrap100: case Wrap120: case WrapCustom: {
        const INT_PTR columns = id == WrapCustom
            ? DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_LINE), main, wrapDialog, 0)
            : wrapPresets[id - Wrap80];
        if (columns > 0 && wrapColumns != static_cast<unsigned>(columns)) {
            wrapColumns = static_cast<unsigned>(columns);
            setting(wrapColumnsSetting, wrapColumns);
            refresh();
        }
        break;
    }
    case ToggleRuler: toggle(ruler, L"Ruler"); break;
    case ToggleNumbers: toggle(numbers, L"LineNumbers"); break;
    case ToggleSpaces: toggle(spaces, L"Spaces"); break;
    case ToggleFullSpaces: toggle(fullSpaces, L"FullSpaces"); break;
    case ToggleTabs: toggle(tabs, L"Tabs"); break;
    case ToggleEol: toggle(eol, L"LineEndings"); break;
    case ToggleEof: toggle(eof, L"EndOfFile"); break;
    case ToggleCurrent: toggle(current, L"CurrentLine"); break;
    case ToggleIndent: toggle(autoIndent, L"AutoIndent"); break;
    case Font: chooseFont(textFont); break;
    case LineNumberFont: chooseFont(lineNumberFont); break;
    case RulerFont: chooseFont(rulerFont); break;
    case ChooseLanguage: chooseLanguage(); break;
    case DefaultLanguage: changeLanguage(L""); break;
    case Tab4: case Tab8: tab = id == Tab4 ? 4 : 8; widest = 0; setting(L"TabWidth", tab); refresh(); break;
    case Light: case Dark: case Blue: theme = id - Light; setting(L"Theme", theme); setTheme(); break;
    case Topmost:
        topmost = !topmost;
        setting(L"Topmost", topmost);
        SetWindowPos(main, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        break;
    case OpenUrl: openUrl(); break;
    case Tag: tagJump(); break;
    case FileSize:
        note(language.format(L"TextSize", L"{1} 行   {2} UTF-16 コード単位",
            {std::to_wstring(doc.rows()), std::to_wstring(doc.length())}));
        break;
    case About:
        MessageBoxW(main, language.text(L"AboutText", L"TPadLike 0.2.0\nUnicode テキストエディタ"), L"TPadLike", MB_OK | MB_ICONINFORMATION);
        break;
    }
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    app.instance = instance;
    wchar_t module[32768];
    const DWORD length = GetModuleFileNameW(nullptr, module, _countof(module));
    if (!length || length >= _countof(module)) return 1;
    app.exe.assign(module, length);
    app.ini = folder(app.exe) + L"TPadLike.ini";
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_TAB_CLASSES};
    InitCommonControlsEx(&controls);
    WNDCLASSEXW type{sizeof(type)};
    type.style = CS_DBLCLKS;
    type.lpfnWndProc = windowProc;
    type.hInstance = instance;
    type.lpszClassName = windowClass;
    type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    type.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    if (!RegisterClassExW(&type)) return 1;
    constexpr int initialWidth = 1536, initialHeight = 803;
    const UINT dpi = GetDpiForSystem();
    const HWND window = CreateWindowExW(0, windowClass, L"TPadLike", WS_OVERLAPPEDWINDOW | WS_VSCROLL | WS_HSCROLL | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(initialWidth, dpi, 96), MulDiv(initialHeight, dpi, 96), nullptr, nullptr, instance, nullptr);
    if (!window) { app.destroyGraphics(); return 1; }
    MONITORINFO monitor{sizeof(monitor)};
    RECT placement;
    if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) && GetWindowRect(window, &placement)) {
        const RECT& work = monitor.rcWork;
        const LONG width = std::min<LONG>(app.px(initialWidth), work.right - work.left);
        const LONG height = std::min<LONG>(app.px(initialHeight), work.bottom - work.top);
        SetWindowPos(window, nullptr, std::clamp(placement.left, work.left, work.right - width),
            std::clamp(placement.top, work.top, work.bottom - height), width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    const HACCEL accelerators = CreateAcceleratorTableW(keys, _countof(keys));
    int argc = 0;
    auto args = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (args) {
        try {
            if (argc > 1) app.open(args[1], Encoding::Auto, false);
            for (int i = 2; i < argc; ++i) app.spawn(args[i]);
        } catch (const std::exception&) { app.alert(app.language.text(L"OpenFailed", L"ファイルを開けませんでした。")); }
        LocalFree(args);
    }
    ShowWindow(window, show);
    UpdateWindow(window);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (app.search && (message.hwnd == app.search || IsChild(app.search, message.hwnd))) {
            if (message.message == WM_KEYDOWN && message.wParam == VK_F3) {
                SendMessageW(app.search, WM_COMMAND, GetKeyState(VK_SHIFT) < 0 ? IDC_FIND_UP : IDC_FIND_DOWN, 0);
                continue;
            }
            if (IsDialogMessageW(app.search, &message)) continue;
        } else if (TranslateAcceleratorW(window, accelerators, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    DestroyAcceleratorTable(accelerators);
    app.destroyGraphics();
    return static_cast<int>(message.wParam);
}
