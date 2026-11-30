// TPadLike App 層(editor.cpp / main.cpp)の編集ファジング。ウィンドウは作らない(app.main は null のまま)。
// 使い方: test_editing.exe [seed=N] [sessions=N] [ops=N]   既定 seed=1 sessions=200 ops=500
//
// 安全のため、MessageBoxW(App::alert/confirm)・実キーボード状態・クリップボード・ダイアログに到達しうる
// 操作(open/save/spawn/openUrl/tagJump/copy/paste/key/command の該当 ID)は呼ばない。
#include "app.h"
#include "testing.h"

#include <random>
#include <string>
#include <vector>

using namespace pad;
using namespace testing;

namespace {

bool atBoundary(View text, Pos at) {
    if (at == 0 || at >= text.size()) return true;
    if (high(text[at - 1]) && low(text[at])) return false;
    if (text[at - 1] == L'\r' && text[at] == L'\n') return false;
    return true;
}

Pos randomBoundary(std::mt19937& rng, View text) {
    Pos at = static_cast<Pos>(rng() % (text.size() + 1));
    if (!atBoundary(text, at)) --at;
    return at;
}

// 文書の不変条件。問題があればその説明を返す。
const char* problem(const Document& doc) {
    const View text = doc.text();
    std::vector<Pos> starts{0};
    const View eol = doc.eol();
    for (size_t p = 0; p < text.size(); ++p) {
        if (high(text[p])) {
            if (p + 1 >= text.size() || !low(text[p + 1])) return "孤立した上位サロゲート";
            ++p;
            continue;
        }
        if (low(text[p])) return "孤立した下位サロゲート";
        if (text[p] == L'\r' || text[p] == L'\n') {
            const size_t at = p;
            if (text[p] == L'\r' && p + 1 < text.size() && text[p + 1] == L'\n') ++p;
            if (text.substr(at, p + 1 - at) != eol) return "文書の改行種別以外の改行がバッファにある";
            starts.push_back(static_cast<Pos>(p + 1));
        }
    }
    if (starts.size() != doc.rows()) return "行数が素朴走査と不一致";
    for (Pos row = 0; row < doc.rows(); ++row) if (doc.start(row) != starts[row]) return "行の開始位置が素朴走査と不一致";
    return nullptr;
}

const wchar_t* const pieces[] = {
    L"a", L"b", L"A", L"B", L" ", L" ", L"\t", L"\t", L"あ", L"漢", L"ｱ", L"ｶﾞ", L"😀", L"𠮷", L"(", L")", L"0", L"　",
    L"\n", L"\r\n", L"\r",
    L"\xd83d", L"\xde00", L"\xd83d\xd83d"   // 孤立サロゲート(入口で U+FFFD に置き換わり、バッファには入らない)
};

std::wstring randomText(std::mt19937& rng, size_t maxPieces, bool breaks) {
    std::wstring out;
    const size_t n = rng() % (maxPieces + 1);
    for (size_t i = 0; i < n; ++i) {
        const wchar_t* piece = pieces[rng() % _countof(pieces)];
        if ((piece[0] == L'\n' || piece[0] == L'\r') && !breaks) continue;
        out += piece;
    }
    return out;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    initConsole();
    unsigned seed = 1, sessions = 200, opsPerSession = 500;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg.rfind(L"seed=", 0) == 0) seed = std::wcstoul(arg.c_str() + 5, nullptr, 10);
        else if (arg.rfind(L"sessions=", 0) == 0) sessions = std::wcstoul(arg.c_str() + 9, nullptr, 10);
        else if (arg.rfind(L"ops=", 0) == 0) opsPerSession = std::wcstoul(arg.c_str() + 4, nullptr, 10);
        else { std::printf("unknown argument: %ls\n", arg.c_str()); return 2; }
    }
    std::printf("test_editing: seed=%u sessions=%u ops=%u\n", seed, sessions, opsPerSession);
    CHECK(app.main == nullptr);   // ウィンドウなしで動かす前提

    section("D. 入口ごとの孤立サロゲート置換と通知");
    {
        const auto repaired = [] { return app.statusNote.find(L"U+FFFD") != std::wstring::npos; };
        const auto reset = [](const wchar_t* text) {
            app.doc.clear();
            app.block = {};
            app.readOnly = false;
            app.caret = app.anchor = 0;
            if (*text) app.insert(text);
            app.caret = app.anchor = 0;
            app.statusNote.clear();
        };
        reset(L"");
        app.type(L"a\xd83d");
        CHECK(app.doc.text() == L"a\xfffd" && repaired() && !problem(app.doc));
        reset(L"");
        app.insert(L"\xde00\xd83d\xde00");
        CHECK(app.doc.text() == L"\xfffd\xd83d\xde00" && repaired() && !problem(app.doc));
        reset(L"");
        app.editBlock(L"\xd83d\r\n\xde00x");
        CHECK(app.doc.text() == L"\xfffd\r\n\xfffdx" && repaired() && !problem(app.doc));
        reset(L"abc");
        app.anchor = 1; app.caret = 2;
        app.query = L"b"; app.replacement = L"\xd83d"; app.matchCase = true;
        app.find(false, true, false);
        CHECK(app.doc.text() == L"a\xfffd" L"c" && repaired() && !problem(app.doc));
        reset(L"abca");
        app.query = L"a"; app.replacement = L"\xde00";
        app.find(false, false, true);
        CHECK(app.doc.text() == L"\xfffd" L"bc\xfffd" && repaired() && !problem(app.doc));
        reset(L"");
        app.type(L"plain");
        CHECK(app.statusNote.empty());
        // 大きな編集で Undo 履歴が破棄されたら通知する。
        app.insert(std::wstring(17 * 1024 * 1024, L'x'));
        CHECK(!app.doc.canUndo() && app.statusNote.find(L"履歴を破棄") != std::wstring::npos);
        app.insert(L"y");
        CHECK(app.doc.canUndo() && app.statusNote.empty());
        app.doc.clear();
    }

    section("D. 失敗理由の文言");
    {
        const auto failure = [](Reason reason, DWORD code = 0, std::wstring kept = L"") {
            Failure f;
            f.reason = reason;
            f.code = code;
            f.kept = std::move(kept);
            return f;
        };
        const auto missing = systemMessage(ERROR_FILE_NOT_FOUND);
        CHECK(!missing.empty() && systemMessage(0).empty());
        CHECK(missing.back() != L'\n' && missing.back() != L'\r');
        const auto opened = openError(failure(Reason::Open, ERROR_FILE_NOT_FOUND));
        CHECK(opened.find(missing) != std::wstring::npos);
        CHECK(openError(failure(Reason::Open, ERROR_SHARING_VIOLATION)).find(systemMessage(ERROR_SHARING_VIOLATION)) != std::wstring::npos);
        const std::wstring texts[] = {opened, openError(failure(Reason::TooLarge)), openError(failure(Reason::Utf16)),
            openError(failure(Reason::Invalid))};
        int distinct = 0;
        for (size_t i = 0; i < _countof(texts); ++i)
            for (size_t j = i + 1; j < _countof(texts); ++j) distinct += texts[i] != texts[j];
        CHECK(distinct == 6);
        CHECK(texts[1].find(L"2GB") != std::wstring::npos && texts[2].find(L"UTF-16") != std::wstring::npos);
        CHECK(saveError(failure(Reason::Unmappable), Encoding::Cp932).find(L"CP932") != std::wstring::npos);
        const auto denied = saveError(failure(Reason::Write, ERROR_ACCESS_DENIED), Encoding::Utf8);
        CHECK(denied.find(systemMessage(ERROR_ACCESS_DENIED)) != std::wstring::npos);
        const std::wstring kept = L"C:\\dir\\.tpadlike-1-2.tmp";
        CHECK(saveError(failure(Reason::Write, ERROR_LOCK_VIOLATION, kept), Encoding::Utf8).find(kept) != std::wstring::npos);
        CHECK(denied.find(L".tmp") == std::wstring::npos);
    }

    section("Search escapes and reverse replacement");
    {
        app.doc.clear();
        app.caret = app.anchor = 0;
        app.insert(L"x\\t\tx");
        app.query = L"\\t";
        app.replacement = L"\\n";
        app.searchEscapes = false;
        app.find(false, false, true);
        CHECK(app.doc.text() == L"x\\n\tx");
        app.searchEscapes = true;
        const auto expanded = std::wstring(L"x\\n") + std::wstring(app.doc.eol()) + L"x";
        app.find(false, false, true);
        CHECK(app.doc.text() == expanded);

        app.doc.clear();
        app.caret = app.anchor = 0;
        app.insert(L"aa");
        app.query = L"a";
        app.replacement = L"za";
        app.anchor = 1;
        app.find(true, true, false);
        CHECK(app.doc.text() == L"aza" && app.lo() == 0 && app.hi() == 1);
        app.doc.clear();
        app.caret = app.anchor = 0;
    }

    section("Display-only column wrapping");
    {
        app.doc.clear();
        app.caret = app.anchor = 0;
        std::wstring text = L"1234567\U0001f600\tAB";
        text.append(app.doc.eol()).append(L"12345678").append(app.doc.eol()).append(L"short");
        app.insert(text);
        app.doc.markSaved();
        app.wrapColumns = 8;
        app.updateWrap();
        CHECK(app.wrapMode == WrapMode::Off && app.displayRows() == 3);
        app.wrapMode = WrapMode::Columns;
        app.updateWrap();
        CHECK(app.displayRows() == 4);
        const auto first = app.displayLine(0), continuation = app.displayLine(1);
        CHECK(first.start == 0 && first.end == 7 && !first.last);
        CHECK(continuation.row == 0 && continuation.start == 7 && continuation.column == 7 && continuation.last);
        CHECK(app.displayLine(2).row == 1 && app.displayLine(2).last);
        CHECK(app.displayPosition(7).row == 1 && app.displayPosition(7, true).col == 7);
        CHECK(app.displayPosition(10).row == 1 && app.displayPosition(10).col == 5);
        CHECK(app.displayOffset({1, 5}) == 10 && app.placeOnDisplay({0, 8}) == 7 && app.trailingWrap == 7);
        CHECK(app.doc.text() == text && !app.doc.dirty());
        CHECK(app.displayOffset({1, 0}) == 7);
        app.replaceRange(0, 7, L"");
        app.updateWrap();
        CHECK(app.displayRows() == 3);
        app.command(Undo);
        app.updateWrap();
        CHECK(app.displayRows() == 4 && app.doc.text() == text);
        app.replaceRange(0, 0, L"short" + std::wstring(app.doc.eol()));
        app.updateWrap();
        CHECK(app.displayRows() == 5 && app.displayLine(2).row == 1 && app.displayLine(2).column == 7);
        CHECK(app.displayLine(2).start == app.doc.start(1) + 7);
        app.command(Undo);
        app.updateWrap();
        CHECK(app.displayRows() == 4 && app.displayLine(1).start == 7 && app.doc.text() == text);
        app.replaceRange(app.doc.start(2), 5, L"abcdefghijk");
        app.updateWrap();
        CHECK(app.displayRows() == 5 && app.displayLine(4).start == app.doc.start(2) + 8);
        app.replaceRange(0, 0, L"x" + std::wstring(app.doc.eol()));
        app.updateWrap();
        CHECK(app.displayRows() == 6 && app.displayLine(5).start == app.doc.start(3) + 8);
        CHECK(app.displayPosition(app.doc.start(3) + 9).row == 5);
        app.wrapMode = WrapMode::Off;
        app.wrapColumns = App::defaultWrapColumns;
        app.doc.clear();
        app.caret = app.anchor = 0;
        app.updateWrap();
    }

    section("Window-edge wrapping");
    {
        App editor;
        const std::wstring text = L"12345678\U0001f600\tAB";
        editor.insert(text);
        editor.doc.markSaved();
        editor.wrapMode = WrapMode::Window;
        editor.gutter = 40;
        editor.inset = 8;
        editor.area.right = editor.origin() + 8 * editor.cell + editor.px(2);
        editor.updateWrap();
        CHECK(editor.displayRows() == 2 && editor.displayLine(1).start == 8);
        editor.area.right -= 2 * editor.cell;
        editor.updateWrap();
        CHECK(editor.displayRows() == 3 && editor.displayLine(1).start == 6 && editor.displayLine(2).start == 11);
        editor.gutter = 0;
        editor.updateWrap();
        CHECK(editor.displayRows() == 2 && editor.displayLine(1).start == 10);
        editor.area.right = editor.origin() + editor.cell + editor.px(2);
        editor.updateWrap();
        CHECK(editor.displayRows() == 12 && editor.displayLine(8).end == 10 && editor.displayLine(9).end == 11);
        CHECK(editor.doc.text() == text && !editor.doc.dirty());

        TempDir temp(L"wrap-settings");
        CHECK(temp.ok());
        editor.ini = temp(L"TPadLike.ini");
        CHECK(writeBytes(editor.ini, "[Editor]\nWrapEnabled=1\nWrapColumns=120\n"));
        editor.readSettings();
        CHECK(editor.wrapMode == WrapMode::Columns && editor.wrapColumns == 120);
        editor.command(ToggleWindowWrap);
        editor.readSettings();
        CHECK(editor.wrapMode == WrapMode::Window && editor.wrapColumns == 120);
        editor.command(ToggleWrap);
        CHECK(editor.wrapMode == WrapMode::Columns);
        editor.command(ToggleWrap);
        editor.readSettings();
        CHECK(editor.wrapMode == WrapMode::Off);
    }

    section("Display language");
    {
        TempDir temp(L"language");
        CHECK(temp.ok());
        const auto pack = temp(L"language.ini");
        const auto settings = temp(L"TPadLike.ini");
        const std::string translations = utf8(L"[Strings]\nUntitled=Sans titre 日本語\n"
            L"MenuFile=&Fichier\\tCtrl+F\nCaretPosition=Col {2}, ligne {1}\nEmpty=\n");
        Language local;
        CHECK(local.isDefault());
        CHECK(View(local.text(L"Untitled", L"無題")) == L"無題");
        CHECK(writeBytes(pack, translations));
        CHECK(local.load(pack));
        CHECK(!local.isDefault());
        CHECK(View(local.text(L"Untitled", L"無題")) == L"Sans titre 日本語");
        CHECK(View(local.text(L"MenuFile", L"ファイル")) == L"&Fichier\tCtrl+F");
        CHECK(View(local.text(L"Empty", L"fallback")) == L"fallback");
        CHECK(local.format(L"CaretPosition", L"{1} 行 {2} 桁", {L"5", L"8"}) == L"Col 8, ligne 5");
        CHECK(writeBytes(pack, "\xef\xbb\xbf" + translations));
        CHECK(local.load(pack));
        Document wide;
        wide.edit({{0, 0, L"[Strings]\r\nUntitled=Other"}}, 0, 0);
        const auto legacy = temp(L"legacy.ini");
        CHECK(wide.save(legacy.c_str(), Encoding::Utf16Le, Newline::CrLf));
        CHECK(!local.load(legacy));
        CHECK(writeBytes(legacy, "[Strings]\nUntitled=\x82\xa0\n"));
        CHECK(!local.load(legacy));
        CHECK(writeBytes(legacy, "[Editor]\nFontHeight=16\n"));
        CHECK(!local.load(legacy));
        CHECK(View(local.text(L"Untitled", L"無題")) == L"Sans titre 日本語");

        App startup;
        startup.exe = temp(L"TPadLike.exe");
        startup.ini = settings;
        CHECK(writeBytes(settings, "[Editor]\nLanguageFile=language.ini\n"));
        startup.readSettings();
        CHECK(View(startup.language.text(L"Untitled", L"無題")) == L"Sans titre 日本語");
        CHECK(writeBytes(temp(L"Language_en.ini"), "[Strings]\nUntitled=Untitled\n"));
        for (const auto* filename : {"Language_en.ini", "Language.en.ini", "English.ini"}) {
            CHECK(writeBytes(settings, std::string("[Editor]\nLanguageFile=") + filename + "\n"));
            startup.readSettings();
            CHECK(View(startup.language.text(L"Untitled", L"無題")) == L"Untitled");
        }
        CHECK(writeBytes(temp(L"English.ini"), "[Strings]\nUntitled=Custom English\n"));
        startup.readSettings();
        CHECK(View(startup.language.text(L"Untitled", L"無題")) == L"Custom English");
        CHECK(writeBytes(settings, "[Editor]\nLanguageFile=missing.ini\n"));
        startup.readSettings();
        CHECK(startup.language.isDefault());
        CHECK(local.load(L"") && local.isDefault());
    }

    section("D. App 層 編集ファジング");

    std::mt19937 rng(seed);
    size_t operations = 0, changes = 0, blockChanges = 0, maxLength = 0, maxRows = 0, repairs = 0;
    size_t perKind[15]{};
    const UINT transforms[] = {Indent, Unindent, SpaceIndent, SpaceUnindent,
        Upper, Lower, FullWidth, HalfWidth};
    const wchar_t* const queries[] = {L"a", L"ab", L"A", L" ", L"\\n", L"\\t", L"あ", L"😀", L"a\\n", L"\\n\\n", L"(", L"　"};
    const wchar_t* const replacements[] = {L"a", L"ab", L"\\n", L"あ", L"😀", L"x\xd83d", L"\xde00y", L"\xde00\xd83d"};
    bool good = true;
    for (unsigned session = 0; session < sessions && good; ++session) {
        app.doc.clear();
        app.doc.newline = static_cast<Newline>(session % 3);
        app.caret = app.anchor = 0;
        app.block = {};
        app.tab = session % 2 ? 8 : 4;
        app.autoIndent = true;
        app.readOnly = false;
        std::vector<std::wstring> undoStack, redoStack;
        for (unsigned op = 0; op < opsPerSession && good; ++op, ++operations) {
            const std::wstring before(app.doc.text());
            const View text = app.doc.text();
            // キャレット・選択・矩形を UI で取りうる形に置く。
            const int placing = rng() % 6;
            if (placing < 2) { app.block = {}; app.caret = app.anchor = randomBoundary(rng, text); }
            else if (placing < 4) { app.block = {}; app.caret = randomBoundary(rng, text); app.anchor = randomBoundary(rng, text); }
            else if (placing == 4) {
                const Point a{static_cast<Pos>(rng() % app.doc.rows()), static_cast<Pos>(rng() % 30)};
                const Point c{static_cast<Pos>(rng() % app.doc.rows()), static_cast<Pos>(rng() % 30)};
                app.block = {true, a, c};
                app.caret = app.anchor = app.offset(c);
            }
            int kind = rng() % 14;
            if (app.doc.length() > 4000) kind = 14;
            bool history = false;
            const char* label = "";
            const char* bad = nullptr;
            try {
                switch (kind) {
                case 0: case 1: label = "type"; app.type(randomText(rng, 6, true)); break;
                case 2: label = "remove"; app.remove(rng() % 2, rng() % 3 == 0); break;
                case 3: {
                    label = "insert/editBlock";
                    const std::wstring clip = randomText(rng, 14, true);
                    if (app.block.active || rng() % 3 == 0) app.editBlock(clip);
                    else app.insert(normalize(clip, app.doc.newline));
                    break;
                }
                case 4: case 5: label = "transform"; app.transform(transforms[rng() % _countof(transforms)]); break;
                case 6: {
                    label = "undo";
                    history = true;
                    const bool can = app.doc.canUndo();
                    if (can != !undoStack.empty()) { bad = "canUndo がモデルと不一致"; break; }
                    app.command(Undo);
                    if (can) {
                        if (app.doc.text() != undoStack.back()) { bad = "Undo 後のテキストがスナップショットと不一致"; break; }
                        redoStack.push_back(before);
                        undoStack.pop_back();
                    } else if (app.doc.text() != before) {
                        bad = "Undo できないのにテキストが変わった";
                    }
                    break;
                }
                case 7: {
                    label = "redo";
                    history = true;
                    const bool can = app.doc.canRedo();
                    if (can != !redoStack.empty()) { bad = "canRedo がモデルと不一致"; break; }
                    app.command(Redo);
                    if (can) {
                        if (app.doc.text() != redoStack.back()) { bad = "Redo 後のテキストがスナップショットと不一致"; break; }
                        undoStack.push_back(before);
                        redoStack.pop_back();
                    } else if (app.doc.text() != before) {
                        bad = "Redo できないのにテキストが変わった";
                    }
                    break;
                }
                case 8: label = "DeleteLine"; app.command(DeleteLine); break;
                case 9: label = "DuplicateLine"; app.command(DuplicateLine); break;
                case 10: case 11: {
                    label = "find/replace";
                    app.query = queries[rng() % _countof(queries)];
                    app.replacement = rng() % 4 ? replacements[rng() % _countof(replacements)] : L"";
                    app.matchCase = rng() % 2;
                    const int mode = rng() % 4;
                    app.find(mode == 0, mode == 1 || mode == 2, mode == 3);
                    break;
                }
                case 12: label = "blockDelete"; if (app.block.active) app.editBlock({}, true, rng() % 2); else app.remove(false); break;
                case 13: label = "return"; app.insert(std::wstring(app.doc.eol())); break;
                default: label = "shrink"; app.block = {}; app.anchor = 0; app.caret = app.doc.length(); app.remove(false); break;
                }
            } catch (const std::exception& e) {
                info("例外 '%s'", e.what());
                bad = "例外が飛んだ";
            }
            ++perKind[kind];
            if (app.statusNote.find(L"U+FFFD") != std::wstring::npos) ++repairs;
            app.statusNote.clear();
            const bool changed = app.doc.text() != before;
            if (changed) {
                ++changes;
                if (app.block.active) ++blockChanges;
                maxLength = std::max<size_t>(maxLength, app.doc.length());
                maxRows = std::max<size_t>(maxRows, app.doc.rows());
            }
            if (!bad && !history && changed) { undoStack.push_back(before); redoStack.clear(); }
            if (!bad) bad = problem(app.doc);
            if (!bad && (app.caret > app.doc.length() || app.anchor > app.doc.length())) bad = "caret/anchor が文書長を超えている";
            if (!bad && (!atBoundary(app.doc.text(), app.caret) || !atBoundary(app.doc.text(), app.anchor)))
                bad = "caret/anchor がサロゲートペアか CRLF の内側にある";
            if (bad) {
                good = false;
                info("%s: %s の後, seed %u session %u op %u (改行種別 %u)", bad, label, seed, session, op, session % 3);
            }
        }
    }
    CHECK(good);
    // 空回りしていないこと: 操作の 1 割以上が実際にテキストを変えている。
    CHECK(changes * 10 >= operations);
    // 孤立サロゲートを含む入力が実際に入口を通っている。
    CHECK(repairs > 0);
    info("%zu 操作(テキストが変わった操作 %zu、矩形が残った変更 %zu、孤立サロゲートを置き換えた操作 %zu、最大 %zu 単位 / %zu 行)",
        operations, changes, blockChanges, repairs, maxLength, maxRows);
    return summary("test_editing");
}
