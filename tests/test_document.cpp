// TPadLike Document 層のテスト(読み込み・保存・編集/Undo のファジング・上限・修正済み不具合・失敗理由)。
// 使い方: test_document.exe [only=load|save|fuzz|limits|known|reasons|utf16|ini|fast|stamp] [seed=N] [scale=P]
//   seed  乱数の基準シード(既定 1)。scale  反復回数の百分率(既定 100)。
#include "document.h"
#include "ini.h"
#include "testing.h"

#include <aclapi.h>
#include <sddl.h>
#include <winioctl.h>
#undef small   // rpcndr.h (aclapi.h 経由) のマクロ

#include <algorithm>
#include <cstring>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace pad;
using namespace testing;

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")

namespace {

TempDir* temp = nullptr;
unsigned baseSeed = 1;
unsigned scalePercent = 100;

std::wstring P(const wchar_t* name) { return (*temp)(name); }
const std::wstring& dir() { return temp->path(); }

// 既定シード 1 のとき、各グループは以前の実測ハーネスと同じシードになる。
unsigned seedFor(unsigned harnessSeed) { return harnessSeed ^ ((baseSeed - 1) * 0x9E3779B9u); }
int scaled(int n) { return std::max(1, static_cast<int>(static_cast<long long>(n) * scalePercent / 100)); }

void setText(Document& doc, const std::wstring& text) {
    std::vector<Edit> edits;
    edits.push_back({0, doc.length(), text});
    doc.edit(std::move(edits), 0, 0);
}

std::vector<Pos> naiveStarts(View text) {
    std::vector<Pos> starts{0};
    for (size_t p = 0; p < text.size(); ++p) {
        if (text[p] == L'\r') {
            if (p + 1 < text.size() && text[p + 1] == L'\n') ++p;
            starts.push_back(static_cast<Pos>(p + 1));
        } else if (text[p] == L'\n') {
            starts.push_back(static_cast<Pos>(p + 1));
        }
    }
    return starts;
}

// 行インデックス(start/end)が素朴走査と一致するか。
bool indexConsistent(const Document& doc) {
    const auto starts = naiveStarts(doc.text());
    if (starts.size() != doc.rows()) return false;
    for (Pos row = 0; row < doc.rows(); ++row) {
        if (doc.start(row) != starts[row]) return false;
        Pos end = row + 1 < starts.size() ? starts[row + 1] : doc.length();
        if (row + 1 < starts.size()) {
            --end;
            if (doc.text()[end] == L'\n' && end > starts[row] && doc.text()[end - 1] == L'\r') --end;
        }
        if (doc.end(row) != end) return false;
    }
    return true;
}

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

// ---------------------------------------------------------------------------------------------
// A. 読み込み

void loadTests() {
    section("A. 読み込み");
    Document doc;
    setText(doc, L"keep");
    const auto unchanged = [&] { return doc.text() == L"keep" && doc.dirty() && doc.canUndo(); };
    CHECK(unchanged());

    // 失敗系: 毎回、元の文書(テキスト・dirty・canUndo)が保たれる。
    CHECK(!doc.load(P(L"missing.txt").c_str(), Encoding::Auto));
    CHECK(unchanged());
    CHECK(!doc.load(dir().c_str(), Encoding::Auto));
    CHECK(unchanged());

    CHECK(writeBytes(P(L"exclusive.txt"), "abc"));
    {
        HANDLE holder = CreateFileW(P(L"exclusive.txt").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(holder != INVALID_HANDLE_VALUE);
        CHECK(!doc.load(P(L"exclusive.txt").c_str(), Encoding::Auto));
        CHECK(unchanged());
        if (holder != INVALID_HANDLE_VALUE) CloseHandle(holder);
    }

    CHECK(writeBytes(P(L"sjis.txt"), "\x82\xa0\x82\xa2\r\n"));
    CHECK(!doc.load(P(L"sjis.txt").c_str(), Encoding::Utf8));
    CHECK(unchanged());

    CHECK(writeBytes(P(L"bombad.txt"), "\xef\xbb\xbf\x82\xa0"));
    CHECK(!doc.load(P(L"bombad.txt").c_str(), Encoding::Auto));
    CHECK(unchanged());

    CHECK(writeBytes(P(L"utf16odd.txt"), std::string("\xff\xfe" "a\0b", 5)));
    CHECK(!doc.load(P(L"utf16odd.txt").c_str(), Encoding::Auto));
    CHECK(unchanged());

    {
        std::mt19937 rng(seedFor(1));
        std::string bytes(65536, '\0');
        for (auto& b : bytes) b = static_cast<char>(rng());
        CHECK(writeBytes(P(L"binary.bin"), bytes));
        CHECK(!doc.load(P(L"binary.bin").c_str(), Encoding::Auto));
        CHECK(unchanged());
    }

    // 成功系
    CHECK(writeBytes(P(L"empty.txt"), ""));
    {
        Document d;
        CHECK(d.load(P(L"empty.txt").c_str(), Encoding::Auto));
        CHECK(d.length() == 0 && d.rows() == 1 && d.encoding == Encoding::Utf8 && !d.dirty());
    }
    CHECK(writeBytes(P(L"bomonly.txt"), "\xef\xbb\xbf"));
    {
        Document d;
        CHECK(d.load(P(L"bomonly.txt").c_str(), Encoding::Auto));
        CHECK(d.length() == 0 && d.encoding == Encoding::Bom);
    }
    CHECK(writeBytes(P(L"utf8.txt"), utf8(L"あい\nう")));
    {
        Document d;
        CHECK(d.load(P(L"utf8.txt").c_str(), Encoding::Auto));
        CHECK(d.text() == L"あい\nう");
        CHECK(d.encoding == Encoding::Utf8 && d.newline == Newline::Lf && d.rows() == 2);
    }
    {
        Document d;
        CHECK(d.load(P(L"sjis.txt").c_str(), Encoding::Auto));
        CHECK(d.text() == L"あい\r\n" && d.encoding == Encoding::Cp932);
    }
    CHECK(writeBytes(P(L"nul.txt"), std::string("a\0b", 3)));
    {
        Document d;
        CHECK(d.load(P(L"nul.txt").c_str(), Encoding::Auto));
        CHECK(d.length() == 3);
    }
    CHECK(writeBytes(P(L"rangelock.txt"), "abc"));
    {
        HANDLE holder = CreateFileW(P(L"rangelock.txt").c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(holder != INVALID_HANDLE_VALUE);
        OVERLAPPED where{};
        const BOOL locked = LockFileEx(holder, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &where);
        CHECK(locked);
        Document d;
        CHECK(d.load(P(L"rangelock.txt").c_str(), Encoding::Auto));
        CHECK(d.text() == L"abc");
        if (locked) UnlockFileEx(holder, 0, MAXDWORD, MAXDWORD, &where);
        if (holder != INVALID_HANDLE_VALUE) CloseHandle(holder);
    }
    CHECK(writeBytes(P(L"mixed.txt"), "a\r\nb\nc\rd\r\n"));
    {
        Document d;
        CHECK(d.load(P(L"mixed.txt").c_str(), Encoding::Auto));
        CHECK(d.text() == L"a\r\nb\r\nc\r\nd\r\n");
        CHECK(d.newline == Newline::CrLf);
        CHECK(indexConsistent(d));
        // 仕様変更(K5 修正): 統一が起きた読み込みは直後から dirty。
        CHECK(d.dirty() && d.unifiedNewlines());
    }
    {
        Document d;
        CHECK(d.load(P(L"utf8.txt").c_str(), Encoding::Auto));
        CHECK(!d.dirty() && !d.unifiedNewlines() && !d.substituted());
    }

    // 改行スープ: 行数・各行の開始位置・行末シーケンスが素朴走査と一致する。
    {
        std::mt19937 rng(seedFor(3));
        const int trials = scaled(400);
        int bad = 0;
        for (int trial = 0; trial < trials; ++trial) {
            std::string bytes;
            const int n = rng() % 200;
            for (int i = 0; i < n; ++i) {
                const int k = rng() % 6;
                bytes += k == 0 ? "\r" : k == 1 ? "\n" : k == 2 ? "\r\n" : "x";
            }
            size_t breaks = 0;
            for (size_t p = 0; p < bytes.size(); ++p) {
                if (bytes[p] == '\r') { if (p + 1 < bytes.size() && bytes[p + 1] == '\n') ++p; ++breaks; }
                else if (bytes[p] == '\n') ++breaks;
            }
            bool good = writeBytes(P(L"soup.txt"), bytes);
            Document d;
            good = good && d.load(P(L"soup.txt").c_str(), Encoding::Auto) && indexConsistent(d) && d.rows() == breaks + 1;
            if (good) {
                const View eol = d.eol();
                for (Pos row = 0; row + 1 < d.rows() && good; ++row)
                    good = d.text().substr(d.end(row), d.start(row + 1) - d.end(row)) == eol;
                // 改行以外の文字は 'x' のみで、数も保たれている。
                const size_t xs = std::count(bytes.begin(), bytes.end(), 'x');
                good = good && static_cast<size_t>(std::count(d.text().begin(), d.text().end(), L'x')) == xs &&
                    d.length() == xs + breaks * eol.size();
            }
            if (!good && ++bad <= 3) info("改行スープ不一致: trial %d", trial);
        }
        CHECK(bad == 0);
        info("改行スープ %d ファイル", trials);
    }
}

// ---------------------------------------------------------------------------------------------
// B. 保存

void saveTests() {
    section("B. 保存");
    const std::wstring sample = L"abc\r\nあいう\r\n😀 end";
    const std::wstring sample932 = L"abc\r\nあいう\r\nend";
    for (int enc = 1; enc <= 4; ++enc) {
        for (int nl = 0; nl < 3; ++nl) {
            const auto format = static_cast<Encoding>(enc);
            const auto breaks = static_cast<Newline>(nl);
            Document doc;
            setText(doc, format == Encoding::Cp932 ? sample932 : sample);
            const auto path = P(L"roundtrip.txt");
            const bool saved = CHECK(doc.save(path.c_str(), format, breaks));
            Document back;
            const bool loaded = CHECK(back.load(path.c_str(), Encoding::Auto));
            if (saved && loaded) {
                if (!CHECK(back.encoding == format && back.newline == breaks && back.text() == normalize(doc.text(), breaks)))
                    info("  往復不一致: 文字コード %d 改行 %d", enc, nl);
            }
        }
    }
    CHECK(countTemps(dir()) == 0);

    {
        CHECK(writeBytes(P(L"keepme.txt"), "original"));
        Document doc;
        setText(doc, L"emoji 😀");
        CHECK(!doc.save(P(L"keepme.txt").c_str(), Encoding::Cp932, Newline::CrLf));
        CHECK(readOr(P(L"keepme.txt")) == "original");
        CHECK(countTemps(dir()) == 0);
    }
    {
        CHECK(writeBytes(P(L"readonly.txt"), "original"));
        CHECK(SetFileAttributesW(P(L"readonly.txt").c_str(), FILE_ATTRIBUTE_READONLY));
        Document doc;
        setText(doc, L"new");
        CHECK(!doc.save(P(L"readonly.txt").c_str(), Encoding::Utf8, Newline::CrLf));
        CHECK(readOr(P(L"readonly.txt")) == "original");
        CHECK(countTemps(dir()) == 0);
        // 属性を付けたまま残す(後始末が読み取り専用ファイルも消せることの確認を兼ねる)。
    }
    {
        Document doc;
        setText(doc, L"new");
        CHECK(!doc.save(P(L"nodir\\file.txt").c_str(), Encoding::Utf8, Newline::CrLf));
        CHECK(GetFileAttributesW(P(L"nodir").c_str()) == INVALID_FILE_ATTRIBUTES);
    }
    // 孤立サロゲート: 保存が失敗したときに元ファイル無傷・tmp なし(失敗自体は K2)。
    {
        std::wstring text = L"important work ";
        text += static_cast<wchar_t>(0xd83d);
        text += L" more";
        Document doc;
        setText(doc, text);
        for (int enc = 1; enc <= 3; ++enc) {
            CHECK(writeBytes(P(L"lone.txt"), "original"));
            const bool ok = doc.save(P(L"lone.txt").c_str(), static_cast<Encoding>(enc), Newline::CrLf);
            if (!ok) CHECK(readOr(P(L"lone.txt")) == "original");
            CHECK(countTemps(dir()) == 0);
        }
    }

    // 4M 単位のチャンク境界をサロゲートペアと CRLF がまたぐ文書。
    {
        const size_t chunk = 4 * 1024 * 1024;
        std::wstring big;
        big.reserve(chunk * 3);
        big.append(chunk - 1, L'a');
        big += L"😀";                               // [chunk-1, chunk] にペア → 第 1 境界をまたぐ
        while (big.size() < chunk * 2 - 2) big += L'あ';
        big += L"\r\n";                              // [2chunk-2, 2chunk-1] に CRLF → 第 1 境界を 1 戻した後の第 2 境界をまたぐ
        big += L"😀";
        while (big.size() < chunk * 2 + chunk / 2) big += L"x\r\n";
        Document doc;
        setText(doc, big);
        for (int nl = 0; nl < 3; ++nl) {
            const auto breaks = static_cast<Newline>(nl);
            CHECK(doc.save(P(L"big.txt").c_str(), Encoding::Utf8, breaks));
            Document back;
            CHECK(back.load(P(L"big.txt").c_str(), Encoding::Auto));
            if (!CHECK(back.text() == normalize(big, breaks))) info("  チャンク境界の往復不一致: 改行 %d", nl);
            CHECK(back.newline == breaks);
            CHECK(indexConsistent(back));
        }
        info("チャンク境界文書 %zu 単位 × 改行 3 種", big.size());
    }
    // 変換バッファの最悪ケース。
    {
        const size_t chunk = 4 * 1024 * 1024;
        const std::wstring breaks(chunk + 100, L'\n');
        Document lf;
        lf.newline = Newline::Lf;
        setText(lf, breaks);
        CHECK(lf.save(P(L"breaks.txt").c_str(), Encoding::Utf8, Newline::CrLf));
        CHECK(fileSize(P(L"breaks.txt")) == static_cast<long long>(breaks.size() * 2));
        const std::wstring wide(chunk + 100, L'漢');
        Document w;
        setText(w, wide);
        CHECK(w.save(P(L"wide.txt").c_str(), Encoding::Utf8, Newline::CrLf));
        CHECK(fileSize(P(L"wide.txt")) == static_cast<long long>(wide.size() * 3));
        CHECK(countTemps(dir()) == 0);
    }
}

// ---------------------------------------------------------------------------------------------
// C. ファジングと上限

const wchar_t* const pieces[] = {
    L"a", L"b", L"A", L"B", L" ", L"\t", L"あ", L"漢", L"ｱ", L"😀", L"𠮷", L"é", L"(", L")", L"0", L"NL", L"NL"
};

std::wstring randomText(std::mt19937& rng, size_t maxPieces, View eol, bool breaks = true) {
    std::wstring out;
    const size_t n = rng() % (maxPieces + 1);
    for (size_t i = 0; i < n; ++i) {
        const wchar_t* piece = pieces[rng() % _countof(pieces)];
        if (piece[0] == L'N') { if (breaks) out += eol; else out += L'z'; }
        else out += piece;
    }
    return out;
}

void documentFuzz() {
    section("C. 編集・Undo・Redo ファジング");
    std::mt19937 rng(seedFor(12345));
    const int sessions = scaled(300);
    size_t operations = 0, multi = 0;
    bool good = true;
    for (int session = 0; session < sessions && good; ++session) {
        Document doc;
        doc.newline = static_cast<Newline>(session % 3);
        const View eol = doc.eol();
        std::wstring model;
        std::vector<std::wstring> undoStack, redoStack;
        for (int op = 0; op < 400 && good; ++op, ++operations) {
            const int kind = rng() % 10;
            const char* what = "";
            if (kind == 0) {
                what = "undo";
                if (!undoStack.empty()) {
                    doc.undo();
                    redoStack.push_back(model);
                    model = undoStack.back();
                    undoStack.pop_back();
                }
            } else if (kind == 1) {
                what = "redo";
                if (!redoStack.empty()) {
                    doc.redo();
                    undoStack.push_back(model);
                    model = redoStack.back();
                    redoStack.pop_back();
                }
            } else {
                const int count = kind < 7 ? 1 : 1 + rng() % 5;
                what = count == 1 ? "edit" : "multi-edit";
                std::vector<Pos> cuts;
                for (int i = 0; i < count * 2; ++i) cuts.push_back(randomBoundary(rng, model));
                std::sort(cuts.begin(), cuts.end());
                std::vector<Edit> edits;
                std::wstring next;
                Pos from = 0;
                for (int i = 0; i < count; ++i) {
                    const Pos at = cuts[i * 2], end = rng() % 3 ? cuts[i * 2 + 1] : at;
                    if (at < from) continue;   // 昇順・非重複を保つ
                    std::wstring insert = randomText(rng, model.size() > 3000 ? 0 : 12, eol);
                    next.append(model, from, at - from);
                    next += insert;
                    from = end;
                    edits.push_back({at, end - at, std::move(insert)});
                }
                next.append(model, from, std::wstring::npos);
                if (edits.size() > 1) ++multi;
                if (next != model) { undoStack.push_back(model); redoStack.clear(); }
                doc.edit(std::move(edits), 0, 0);
                model = std::move(next);
            }
            const char* problem = nullptr;
            if (doc.text() != model) problem = "全文が参照モデルと不一致";
            else if (!indexConsistent(doc)) problem = "行インデックスが素朴走査と不一致";
            else if (doc.canUndo() != !undoStack.empty()) problem = "canUndo がモデルと不一致";
            else if (doc.canRedo() != !redoStack.empty()) problem = "canRedo がモデルと不一致";
            else {
                Pos longest = 0;
                for (Pos row = 0; row < doc.rows(); ++row) longest = std::max(longest, doc.end(row) - doc.start(row));
                if (doc.longestUnits() < longest) problem = "longestUnits() が実最長行より小さい";
            }
            if (problem) {
                good = false;
                info("%s: session %d op %d (%s, 改行種別 %d)", problem, session, op, what, session % 3);
            }
        }
    }
    CHECK(good);
    info("%zu 操作(うち複数編集 %zu)を std::wstring の参照モデルと比較", operations, multi);
}

bool naiveMatch(View text, Pos p, View needle, bool matchCase) {
    if (p + needle.size() > text.size()) return false;
    for (size_t i = 0; i < needle.size(); ++i) {
        wchar_t a = text[p + i], b = needle[i];
        if (!matchCase) {
            if (a >= L'A' && a <= L'Z') a += 32;
            if (b >= L'A' && b <= L'Z') b += 32;
        }
        if (a != b) return false;
    }
    return atBoundary(text, p) && atBoundary(text, p + static_cast<Pos>(needle.size()));
}

// 大文字小文字の対応を持つ非 ASCII 文字を含まない字母(素朴な ASCII 畳み込みが正確になる)。
const wchar_t* const alphabet[] = {L"a", L"b", L"A", L"B", L"c", L" ", L"\r\n", L"あ", L"😀", L"𠮷", L"\t", L"ab", L"aB"};

void finderFuzz() {
    section("C. Finder / 桁計算 / replaceAll ファジング");
    std::mt19937 rng(seedFor(99));
    bool good = true;
    size_t searches = 0;
    int caseModes[2] = {0, 0};
    const int finderTrials = scaled(20000);
    for (int trial = 0; trial < finderTrials && good; ++trial) {
        std::wstring text, needle;
        const int n = rng() % 60;
        for (int i = 0; i < n; ++i) text += alphabet[rng() % _countof(alphabet)];
        const int m = 1 + rng() % 4;
        for (int i = 0; i < m; ++i) needle += alphabet[rng() % _countof(alphabet)];
        if (rng() % 8 == 0 && needle.size() > 1) needle.erase(0, 1);   // ペアや CRLF の途中から始まる検索語
        const bool matchCase = rng() % 2;
        ++caseModes[matchCase];
        Finder finder(needle, matchCase);
        for (Pos from = 0; from <= text.size() + 1 && good; ++from, ++searches) {
            Pos expected = absent;
            for (Pos p = from; p + needle.size() <= text.size(); ++p) if (naiveMatch(text, p, needle, matchCase)) { expected = p; break; }
            good = finder.next(text, from) == expected;
            Pos back = absent;
            if (from && text.size() >= needle.size()) {
                for (Pos p = std::min<Pos>(from - 1, static_cast<Pos>(text.size() - needle.size()));; --p) {
                    if (naiveMatch(text, p, needle, matchCase)) { back = p; break; }
                    if (!p) break;
                }
            }
            good = good && finder.prior(text, from) == back;
            if (!good) info("Finder 不一致: trial %d from %u matchCase %d", trial, from, matchCase);
        }
    }
    CHECK(good);
    CHECK(caseModes[0] > 0 && caseModes[1] > 0);
    info("Finder::next/prior %zu 回を素朴走査と比較(%d 試行)", searches, finderTrials);

    good = true;
    const int columnTrials = scaled(20000);
    for (int trial = 0; trial < columnTrials && good; ++trial) {
        std::wstring line = randomText(rng, 60, L"", false);
        const unsigned tabs = rng() % 2 ? 4 : 8;
        std::vector<Pos> columns{0};
        std::vector<Pos> offsets{0};
        for (Pos p = 0, col = 0; p < line.size();) {
            col += cellWidth(line[p], col, tabs);
            p = step(line, p);
            columns.push_back(col);
            offsets.push_back(p);
        }
        for (size_t i = 0; i < offsets.size() && good; ++i) good = columnOf(line, offsets[i], tabs) == columns[i];
        for (Pos column = 0; column <= columns.back() + 2 && good; ++column) {
            size_t i = 0;
            while (i + 1 < columns.size() && columns[i + 1] <= column) ++i;
            Pos visual = 0;
            good = offsetAt(line, column, tabs, false, &visual) == offsets[i] && visual == columns[i];
            size_t j = i;
            if (i + 1 < columns.size() && columns[i] < column && !(column - columns[i] < columns[i + 1] - column)) j = i + 1;
            good = good && offsetAt(line, column, tabs, true) == offsets[j];
        }
        if (!good) info("columnOf/offsetAt 不一致: trial %d", trial);
    }
    CHECK(good);
    info("columnOf/offsetAt %d 試行をスカラー定義と比較", columnTrials);

    good = true;
    const int replaceTrials = scaled(5000);
    for (int trial = 0; trial < replaceTrials && good; ++trial) {
        Document doc;
        std::wstring text;
        const int n = rng() % 80;
        for (int i = 0; i < n; ++i) text += alphabet[rng() % _countof(alphabet)];
        setText(doc, text);
        std::wstring needle, replacement;
        const int m = 1 + rng() % 3;
        for (int i = 0; i < m; ++i) needle += alphabet[rng() % _countof(alphabet)];
        const int r = rng() % 3;
        for (int i = 0; i < r; ++i) replacement += alphabet[rng() % _countof(alphabet)];
        const bool matchCase = rng() % 2;
        Finder finder(needle, matchCase);
        std::wstring expected;
        Pos from = 0, hits = 0;
        for (Pos p = 0; p + needle.size() <= text.size();) {
            if (naiveMatch(text, p, needle, matchCase)) {
                expected.append(text, from, p - from);
                expected += replacement;
                p += static_cast<Pos>(needle.size());
                from = p;
                ++hits;
            } else {
                ++p;
            }
        }
        expected.append(text, from, std::wstring::npos);
        const Pos count = doc.replaceAll(finder, replacement, 0);
        good = count == hits && doc.text() == expected && indexConsistent(doc);
        if (good && expected != text) { doc.undo(); good = doc.text() == text && indexConsistent(doc); }
        if (!good) info("replaceAll 不一致: trial %d", trial);
    }
    CHECK(good);
    info("replaceAll %d 試行を参照モデルと比較(Undo で復元)", replaceTrials);
}

void limitTests() {
    section("C. 上限");
    {
        Document small;
        setText(small, std::wstring(100, L'a'));
        bool threw = false;
        int rounds = 0;
        try {
            for (; rounds < 8; ++rounds) small.replaceAll(Finder(L"a", true), std::wstring(100, L'a'), 0);
        } catch (const std::length_error&) {
            threw = true;
        } catch (const std::bad_alloc&) {
            threw = true;
        }
        CHECK(threw);
        CHECK(indexConsistent(small));
        CHECK(small.length() == small.text().size());
        info("指数的な replaceAll: %d 回目で例外=%d、長さ %u", rounds + 1, threw, small.length());
    }
    // 特性記録: 履歴予算 (32MB) を超える 20M 文字の挿入は適用されるが Undo 履歴は捨てられる。
    {
        Document doc;
        setText(doc, L"first");
        CHECK(doc.canUndo());
        std::vector<Edit> edits;
        edits.push_back({5, 0, std::wstring(20 * 1024 * 1024, L'x')});
        doc.edit(std::move(edits), 0, 0);
        CHECK(doc.length() == 5 + 20 * 1024 * 1024);
        CHECK(!doc.canUndo());
        CHECK(doc.dirty());
        CHECK(indexConsistent(doc));
    }
}

// ---------------------------------------------------------------------------------------------
// F. 修正済みの既知不具合 (K1〜K5)

FILETIME creationOf(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data);
    return data.ftCreationTime;
}

bool sameTime(FILETIME a, FILETIME b) { return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime; }

// 作成日時を 2001-01-01 にする(保存で新しいファイルに置き換わると現在時刻になり、区別できる)。
bool setOldCreation(const std::wstring& path, FILETIME& stamp) {
    SYSTEMTIME when{2001, 1, 1, 1, 0, 0, 0, 0};
    if (!SystemTimeToFileTime(&when, &stamp)) return false;
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = SetFileTime(h, &stamp, nullptr, nullptr) != 0;
    CloseHandle(h);
    return ok && sameTime(creationOf(path), stamp);
}

// ファイルの識別子(ボリューム内のファイル番号)。ReplaceFileW 経路では一時ファイルの番号に変わり、直接上書きでは変わらない。
uint64_t idOf(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(h, &info) != 0;
    CloseHandle(h);
    return ok ? (uint64_t(info.nFileIndexHigh) << 32 | info.nFileIndexLow) : 0;
}

DWORD linksOf(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(h, &info) != 0;
    CloseHandle(h);
    return ok ? info.nNumberOfLinks : 0;
}

std::wstring daclOf(const std::wstring& path) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, nullptr,
        &descriptor) != ERROR_SUCCESS) return L"";
    wchar_t* text = nullptr;
    std::wstring out;
    if (ConvertSecurityDescriptorToStringSecurityDescriptorW(descriptor, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr)) {
        out = text;
        LocalFree(text);
    }
    LocalFree(descriptor);
    return out;
}

// 継承しない明示的な DACL(Everyone フルコントロールのみ)を付ける。
bool setExplicitDacl(const std::wstring& path) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;WD)", SDDL_REVISION_1, &descriptor, nullptr)) return false;
    BOOL present = FALSE, defaulted = FALSE;
    PACL acl = nullptr;
    bool ok = GetSecurityDescriptorDacl(descriptor, &present, &acl, &defaulted) && present;
    ok = ok && SetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS;
    LocalFree(descriptor);
    return ok;
}

std::wstring loneText() {
    std::wstring text = L"important work ";
    text += static_cast<wchar_t>(0xd83d);
    text += L" more";
    return text;
}

const char* const longOriginal = "original contents that are much longer than the new text\r\n";

void knownIssues() {
    section("F. 修正済みの既知不具合 (K1〜K5)");
    // K1: 1 バイト壊れた UTF-8 ファイル。厳密読込は false で無傷、置換モードは U+FFFD 入りで開ける。
    {
        const std::string clean = utf8(L"日本語のテキストです。\r\n二行目もあります。\r\n");
        std::string damaged = clean;
        damaged[10] = '\xff';
        CHECK(writeBytes(P(L"damaged.txt"), damaged));
        Document d;
        setText(d, L"keep");
        Failure f;
        CHECK(!d.load(P(L"damaged.txt").c_str(), Encoding::Auto, false, &f));
        CHECK(f.reason == Reason::Invalid);
        CHECK(d.text() == L"keep" && d.dirty() && d.canUndo() && !d.substituted());
        CHECK(d.load(P(L"damaged.txt").c_str(), Encoding::Auto, true, &f));
        CHECK(f.reason == Reason::None);
        CHECK(d.text().find(L'\xfffd') != View::npos);
        CHECK(d.substituted() && d.encoding == Encoding::Utf8);
        CHECK(d.text().starts_with(L"日本") && d.text().ends_with(L"二行目もあります。\r\n") && wellFormed(d.text()));
    }
    // K2: 孤立サロゲート。UTF-8 系は EF BF BD として保存でき、CP932 は理由と位置付きで失敗する。
    {
        Document doc;
        setText(doc, loneText());
        for (const Encoding enc : {Encoding::Utf8, Encoding::Bom}) {
            CHECK(writeBytes(P(L"lone_k2.txt"), "original"));
            CHECK(doc.save(P(L"lone_k2.txt").c_str(), enc, Newline::CrLf));
            const std::string prefix = enc == Encoding::Bom ? "\xef\xbb\xbf" : "";
            CHECK(readOr(P(L"lone_k2.txt")) == prefix + "important work \xef\xbf\xbd more");
            Document back;
            CHECK(back.load(P(L"lone_k2.txt").c_str(), Encoding::Auto));
            CHECK(back.text() == L"important work \xfffd more" && back.encoding == enc);
        }
        CHECK(writeBytes(P(L"lone_k2.txt"), "original"));
        Failure f;
        CHECK(!doc.save(P(L"lone_k2.txt").c_str(), Encoding::Cp932, Newline::CrLf, &f));
        CHECK(f.reason == Reason::Unmappable && f.offset == 15);
        CHECK(readOr(P(L"lone_k2.txt")) == "original");
        CHECK(countTemps(dir()) == 0);
    }
    // K3: 上書き保存(ReplaceFileW 経路)で ADS・隠し属性・作成日時・明示 ACL が保たれる。
    {
        const auto path = P(L"meta.txt");
        CHECK(writeBytes(path, longOriginal));
        const bool stream = writeBytes(path + L":note", "stream data");
        FILETIME stamp{};
        const bool dated = setOldCreation(path, stamp);
        const bool secured = setExplicitDacl(path);
        const std::wstring acl = secured ? daclOf(path) : L"";
        const bool hidden = SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_HIDDEN) != 0;
        const uint64_t before = idOf(path);
        Document doc;
        setText(doc, L"new");
        CHECK(doc.save(path.c_str(), Encoding::Utf8, Newline::CrLf));
        CHECK(readOr(path) == "new");
        CHECK(countTemps(dir()) == 0);
        CHECK(linksOf(path) == 1);
        CHECK(before != 0 && idOf(path) != before);   // 直接上書きへ落ちず ReplaceFileW 経路を通った
        if (stream) {
            std::string data;
            CHECK(readBytes(path + L":note", data) && data == "stream data");
        } else SKIP("K3a: 代替データストリームを作成できない環境");
        if (hidden) CHECK((GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_HIDDEN) != 0);
        else SKIP("K3b: 隠し属性を設定できない環境");
        if (dated) CHECK(sameTime(creationOf(path), stamp));
        else SKIP("K3: 作成日時を設定できない環境");
        if (secured && !acl.empty()) {
            if (!CHECK(daclOf(path) == acl)) info("DACL 保存前 %ls / 保存後 %ls", acl.c_str(), daclOf(path).c_str());
        } else SKIP("K3: 明示的な DACL を設定できない環境");
    }
    // K3c: ハードリンク(直接上書き経路)。リンク先から新内容が見え、リンク数・ADS・属性・作成日時が保たれる。
    {
        const auto path = P(L"linked.txt");
        const auto link = P(L"linked_link.txt");
        CHECK(writeBytes(path, longOriginal));
        if (CreateHardLinkW(link.c_str(), path.c_str(), nullptr)) {
            const bool stream = writeBytes(path + L":note", "stream data");
            FILETIME stamp{};
            const bool dated = setOldCreation(path, stamp);
            const bool hidden = SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_HIDDEN) != 0;
            const uint64_t before = idOf(path);
            Document doc;
            setText(doc, L"new");
            CHECK(doc.save(path.c_str(), Encoding::Utf8, Newline::CrLf));
            CHECK(readOr(path) == "new");
            CHECK(readOr(link) == "new");
            CHECK(before != 0 && idOf(path) == before && idOf(link) == before);
            CHECK(linksOf(path) == 2 && linksOf(link) == 2);
            CHECK(countTemps(dir()) == 0);
            std::string data;
            if (stream) CHECK(readBytes(link + L":note", data) && data == "stream data");
            if (hidden) CHECK((GetFileAttributesW(link.c_str()) & FILE_ATTRIBUTE_HIDDEN) != 0);
            if (dated) CHECK(sameTime(creationOf(path), stamp));
            // 保存の向きを逆にしても(リンク側から保存)、もう一方に反映される。
            setText(doc, L"again");
            CHECK(doc.save(link.c_str(), Encoding::Utf8, Newline::CrLf));
            CHECK(readOr(path) == "again" && linksOf(path) == 2);
        } else {
            SKIP("K3c: ハードリンクを作成できない環境");
        }
    }
    // K4: 保存先を他ハンドルが削除共有なしで開いている。書き込み共有があれば直接上書きで保存できる。
    {
        const auto path = P(L"inuse.txt");
        CHECK(writeBytes(path, longOriginal));
        HANDLE other = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(other != INVALID_HANDLE_VALUE);
        Document doc;
        setText(doc, L"new");
        CHECK(doc.save(path.c_str(), Encoding::Utf8, Newline::CrLf));
        if (other != INVALID_HANDLE_VALUE) CloseHandle(other);
        CHECK(readOr(path) == "new");
        CHECK(countTemps(dir()) == 0);
    }
    // 書き込み共有もなければ失敗し、元ファイル無傷・一時ファイルなし。
    {
        const auto path = P(L"inuse_noshare.txt");
        CHECK(writeBytes(path, "original"));
        HANDLE other = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(other != INVALID_HANDLE_VALUE);
        Document doc;
        setText(doc, L"new");
        Failure f;
        CHECK(!doc.save(path.c_str(), Encoding::Utf8, Newline::CrLf, &f));
        CHECK(f.reason == Reason::Write && f.code == ERROR_SHARING_VIOLATION && f.kept.empty());
        if (other != INVALID_HANDLE_VALUE) CloseHandle(other);
        CHECK(readOr(path) == "original");
        CHECK(countTemps(dir()) == 0);
    }
    // K5: 改行混在は統一するが、読み込み直後から保存まで dirty。
    {
        CHECK(writeBytes(P(L"mixed_k5.txt"), "a\r\nb\nc\rd\r\n"));
        Document d;
        CHECK(d.load(P(L"mixed_k5.txt").c_str(), Encoding::Auto));
        CHECK(d.unifiedNewlines() && d.newline == Newline::CrLf);
        CHECK(d.dirty());
        std::vector<Edit> edits;
        edits.push_back({0, 0, L"x"});
        d.edit(std::move(edits), 0, 1);
        CHECK(d.dirty());
        d.undo();
        CHECK(d.text() == L"a\r\nb\r\nc\r\nd\r\n" && !d.canUndo());
        CHECK(d.dirty());
        CHECK(d.save(P(L"mixed_k5_out.txt").c_str(), d.encoding, d.newline));
        CHECK(!d.dirty());
        CHECK(readOr(P(L"mixed_k5_out.txt")) == "a\r\nb\r\nc\r\nd\r\n");
    }
    {
        CHECK(writeBytes(P(L"single_k5.txt"), "a\nb\nc"));
        Document d;
        CHECK(d.load(P(L"single_k5.txt").c_str(), Encoding::Auto));
        CHECK(!d.unifiedNewlines() && !d.dirty());
        std::vector<Edit> edits;
        edits.push_back({0, 0, L"x"});
        d.edit(std::move(edits), 0, 1);
        CHECK(d.dirty());
        d.undo();
        CHECK(!d.dirty());
    }
}

// ---------------------------------------------------------------------------------------------
// G. 失敗理由・置換モード・wellFormed・置き換え経路

void failureTests() {
    section("G. 失敗理由");
    Document doc;
    setText(doc, L"keep");
    Failure f;
    CHECK(!doc.load(P(L"missing.txt").c_str(), Encoding::Auto, false, &f));
    CHECK(f.reason == Reason::Open && f.code == ERROR_FILE_NOT_FOUND);
    CHECK(!doc.load(dir().c_str(), Encoding::Auto, false, &f));
    CHECK(f.reason == Reason::Open && f.code == ERROR_ACCESS_DENIED);
    CHECK(writeBytes(P(L"locked.txt"), "abc"));
    {
        HANDLE holder = CreateFileW(P(L"locked.txt").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(holder != INVALID_HANDLE_VALUE);
        CHECK(!doc.load(P(L"locked.txt").c_str(), Encoding::Auto, true, &f));
        CHECK(f.reason == Reason::Open && f.code == ERROR_SHARING_VIOLATION);
        if (holder != INVALID_HANDLE_VALUE) CloseHandle(holder);
    }
    CHECK(writeBytes(P(L"sjis_g.txt"), "\x82\xa0\x82\xa2"));
    CHECK(!doc.load(P(L"sjis_g.txt").c_str(), Encoding::Utf8, false, &f));
    CHECK(f.reason == Reason::Invalid);
    CHECK(writeBytes(P(L"utf16le.txt"), std::string("\xff\xfe" "a\0", 4)));
    CHECK(writeBytes(P(L"plain16.txt"), std::string("a\0", 2)));
    CHECK(writeBytes(P(L"utf16be.txt"), std::string("\xfe\xff\0a", 4)));
    {
        int good = 0;
        for (const auto* name : {L"utf16le.txt", L"utf16be.txt", L"plain16.txt"})
            for (int enc = 0; enc <= 4; ++enc)
                for (const bool lossy : {false, true}) {
                    const bool le = !wcscmp(name, L"utf16le.txt"), be = !wcscmp(name, L"utf16be.txt");
                    if (le ? enc == 0 || enc == 4 : !be && enc != 4) continue;
                    f = {};
                    good += !doc.load(P(name).c_str(), static_cast<Encoding>(enc), lossy, &f) && f.reason == Reason::Utf16;
                }
        CHECK(good == 6 + 10 + 2);
    }
    CHECK(doc.text() == L"keep" && doc.dirty() && doc.canUndo());
    // 2GB 超(スパースファイルで実体を確保せずに作る)。
    {
        const auto huge = P(L"huge.bin");
        HANDLE h = CreateFileW(huge.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD bytes = 0;
        LARGE_INTEGER size{};
        size.QuadPart = int64_t(maxText) + 1;
        const bool made = h != INVALID_HANDLE_VALUE && DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &bytes, nullptr) &&
            SetFilePointerEx(h, size, nullptr, FILE_BEGIN) && SetEndOfFile(h);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (made) {
            CHECK(!doc.load(huge.c_str(), Encoding::Auto, true, &f));
            CHECK(f.reason == Reason::TooLarge);
            CHECK(doc.text() == L"keep");
        } else {
            SKIP("2GB 超のスパースファイルを作成できない環境");
        }
        DeleteFileW(huge.c_str());
    }
    // 成功すると理由は None に戻る。
    CHECK(writeBytes(P(L"plain_g.txt"), "plain"));
    f.reason = Reason::Write;
    CHECK(doc.load(P(L"plain_g.txt").c_str(), Encoding::Auto, false, &f) && f.reason == Reason::None);

    // 保存: 表せない文字の位置(UTF-16 単位、チャンク・改行変換をまたいでもバッファ上の位置)。
    {
        Document d;
        setText(d, L"emoji 😀 end");
        CHECK(!d.save(P(L"unmap.txt").c_str(), Encoding::Cp932, Newline::CrLf, &f));
        CHECK(f.reason == Reason::Unmappable && f.offset == 6);
        const size_t chunk = 4 * 1024 * 1024;
        std::wstring big = L"ab\r\n";
        big.append(chunk, L'あ');
        big += L"😀";
        setText(d, big);
        CHECK(!d.save(P(L"unmap.txt").c_str(), Encoding::Cp932, Newline::Lf, &f));
        CHECK(f.reason == Reason::Unmappable && f.offset == 4 + chunk);
        CHECK(GetFileAttributesW(P(L"unmap.txt").c_str()) == INVALID_FILE_ATTRIBUTES);
        CHECK(countTemps(dir()) == 0);
    }
    {
        CHECK(writeBytes(P(L"readonly_g.txt"), "original"));
        CHECK(SetFileAttributesW(P(L"readonly_g.txt").c_str(), FILE_ATTRIBUTE_READONLY));
        Document d;
        setText(d, L"new");
        CHECK(!d.save(P(L"readonly_g.txt").c_str(), Encoding::Utf8, Newline::CrLf, &f));
        CHECK(f.reason == Reason::Write && f.code == ERROR_ACCESS_DENIED && f.kept.empty());
        CHECK(readOr(P(L"readonly_g.txt")) == "original");
        CHECK(!d.save(P(L"nodir\\file.txt").c_str(), Encoding::Utf8, Newline::CrLf, &f));
        CHECK(f.reason == Reason::Write && f.code == ERROR_PATH_NOT_FOUND);
        CHECK(countTemps(dir()) == 0);
    }

    section("G. 置換モード");
    const std::string damagedUtf8 = "ok\xff" "end\r\n";
    CHECK(writeBytes(P(L"bad8.txt"), damagedUtf8));
    CHECK(writeBytes(P(L"bad8bom.txt"), "\xef\xbb\xbf" + damagedUtf8));
    CHECK(writeBytes(P(L"bad932.txt"), "\x82\xa0\x85\x40\x82\xa2"));   // あ・未定義(0x8540)・い
    struct Case { const wchar_t* file; Encoding requested, expected; };
    for (const Case c : {Case{L"bad8.txt", Encoding::Auto, Encoding::Utf8}, Case{L"bad8.txt", Encoding::Utf8, Encoding::Utf8},
             Case{L"bad8.txt", Encoding::Bom, Encoding::Bom}, Case{L"bad8bom.txt", Encoding::Auto, Encoding::Bom},
             Case{L"bad8bom.txt", Encoding::Bom, Encoding::Bom}}) {
        Document d;
        CHECK(!d.load(P(c.file).c_str(), c.requested, false, &f) && f.reason == Reason::Invalid);
        const bool ok = CHECK(d.load(P(c.file).c_str(), c.requested, true, &f));
        if (!CHECK(ok && d.text() == L"ok\xfffd" L"end\r\n" && d.substituted() && d.encoding == c.expected))
            info("置換モード不一致: %ls 指定 %d", c.file, static_cast<int>(c.requested));
    }
    {
        Document d;
        CHECK(!d.load(P(L"bad932.txt").c_str(), Encoding::Cp932, false, &f) && f.reason == Reason::Invalid);
        CHECK(!d.load(P(L"bad932.txt").c_str(), Encoding::Auto, false, &f) && f.reason == Reason::Invalid);
        CHECK(d.load(P(L"bad932.txt").c_str(), Encoding::Cp932, true, &f));
        CHECK(d.substituted() && d.encoding == Encoding::Cp932 && wellFormed(d.text()));
        CHECK(d.text().size() >= 3 && d.text().front() == L'あ' && d.text().back() == L'い');
        info("CP932 置換モード: 不正部分は %zu 単位(先頭 U+%04X)", d.text().size() - 2, d.text().size() > 2 ? d.text()[1] : 0);
        // 自動判別 + 置換モードでも、CP932 として正しいファイルは置換なしの CP932 で読む。
        CHECK(d.load(P(L"sjis_g.txt").c_str(), Encoding::Auto, true, &f));
        CHECK(d.encoding == Encoding::Cp932 && !d.substituted() && d.text() == L"あい");
        // UTF-8 としても CP932 としても不正なら、UTF-8 の置換読みになる。
        CHECK(d.load(P(L"bad932.txt").c_str(), Encoding::Auto, true, &f));
        CHECK(d.encoding == Encoding::Utf8 && d.substituted() && d.text().find(L'\xfffd') != View::npos);
    }
    {
        Document d;
        CHECK(d.load(P(L"plain_g.txt").c_str(), Encoding::Auto, true, &f));
        CHECK(!d.substituted() && d.text() == L"plain" && !d.dirty());
        // 置換ありフラグは保存成功・別ファイルの読み込み・新規でクリアされ、失敗した操作では残る。
        CHECK(d.load(P(L"bad8.txt").c_str(), Encoding::Auto, true, &f) && d.substituted());
        CHECK(!d.load(P(L"missing.txt").c_str(), Encoding::Auto, false, &f) && d.substituted());
        CHECK(!d.save(P(L"nodir\\x.txt").c_str(), Encoding::Utf8, Newline::CrLf, &f) && d.substituted());
        CHECK(d.save(P(L"bad8_saved.txt").c_str(), Encoding::Utf8, Newline::CrLf, &f) && !d.substituted());
        CHECK(readOr(P(L"bad8_saved.txt")) == "ok\xef\xbf\xbd" "end\r\n");
        CHECK(d.load(P(L"bad8.txt").c_str(), Encoding::Auto, true, &f) && d.substituted());
        CHECK(d.load(P(L"plain_g.txt").c_str(), Encoding::Auto, false, &f) && !d.substituted());
        CHECK(d.load(P(L"bad8.txt").c_str(), Encoding::Auto, true, &f) && d.substituted());
        d.clear();
        CHECK(!d.substituted() && !d.unifiedNewlines());
    }

    section("G. wellFormed");
    {
        const wchar_t hi = 0xd83d, lo = 0xde00, fffd = 0xfffd;
        struct Sample { std::wstring in, out; Pos count; };
        const Sample samples[] = {
            {L"", L"", 0},
            {L"abc", L"abc", 0},
            {std::wstring{L'a', hi, L'b'}, std::wstring{L'a', fffd, L'b'}, 1},      // 孤立上位
            {std::wstring{L'a', lo, L'b'}, std::wstring{L'a', fffd, L'b'}, 1},      // 孤立下位
            {std::wstring{hi, lo}, std::wstring{hi, lo}, 0},                         // 正しいペア
            {std::wstring{L'a', hi}, std::wstring{L'a', fffd}, 1},                   // 末尾の孤立上位
            {std::wstring{lo, hi}, std::wstring{fffd, fffd}, 2},                     // 逆順
            {std::wstring{hi, hi, lo}, std::wstring{fffd, hi, lo}, 1},               // 上位の連続
            {std::wstring{hi, lo, lo}, std::wstring{hi, lo, fffd}, 1},
        };
        int good = 0;
        for (const auto& s : samples) {
            std::wstring text = s.in;
            const Pos count = makeWellFormed(text);
            good += count == s.count && text == s.out && wellFormed(text) && wellFormed(s.in) == (s.count == 0);
        }
        CHECK(good == static_cast<int>(_countof(samples)));
    }

    section("G. 置き換え経路と切り詰め");
    // ReplaceFileW 経路: 長い元ファイルへ短い内容・空の内容を保存しても古い末尾が残らない。
    {
        const auto path = P(L"shrink.txt");
        CHECK(writeBytes(path, longOriginal));
        const uint64_t before = idOf(path);
        Document d;
        setText(d, L"short");
        CHECK(d.save(path.c_str(), Encoding::Utf8, Newline::CrLf));
        CHECK(readOr(path) == "short");
        CHECK(before != 0 && idOf(path) != before);
        setText(d, L"");
        CHECK(d.save(path.c_str(), Encoding::Bom, Newline::CrLf));
        CHECK(readOr(path) == "\xef\xbb\xbf");
        CHECK(linksOf(path) == 1 && countTemps(dir()) == 0);
    }
    // 直接上書き経路(ハードリンク)。
    {
        const auto path = P(L"shrink_linked.txt");
        const auto link = P(L"shrink_linked2.txt");
        CHECK(writeBytes(path, longOriginal));
        if (CreateHardLinkW(link.c_str(), path.c_str(), nullptr)) {
            Document d;
            setText(d, L"short\r\nx");
            CHECK(d.save(path.c_str(), Encoding::Utf8, Newline::Lf));
            CHECK(readOr(path) == "short\nx" && readOr(link) == "short\nx");
            setText(d, L"");
            CHECK(d.save(path.c_str(), Encoding::Utf8, Newline::CrLf));
            CHECK(fileSize(path) == 0 && fileSize(link) == 0 && linksOf(path) == 2);
            CHECK(countTemps(dir()) == 0);
        } else {
            SKIP("直接上書き経路: ハードリンクを作成できない環境");
        }
    }
    // 直接上書き経路(ReplaceFileW が共有違反で失敗したときの代替)。
    {
        const auto path = P(L"shrink_shared.txt");
        CHECK(writeBytes(path, longOriginal));
        HANDLE other = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(other != INVALID_HANDLE_VALUE);
        const uint64_t before = idOf(path);
        Document d;
        setText(d, L"tiny");
        CHECK(d.save(path.c_str(), Encoding::Utf8, Newline::CrLf));
        if (other != INVALID_HANDLE_VALUE) CloseHandle(other);
        CHECK(readOr(path) == "tiny");
        CHECK(before != 0 && idOf(path) == before);
        CHECK(countTemps(dir()) == 0);
    }
    // 直接上書きの途中で失敗(保存先全体にバイト範囲ロック)→ 一時ファイルを残し、そのパスを返す。
    {
        const auto path = P(L"interrupted.txt");
        CHECK(writeBytes(path, "original"));
        HANDLE holder = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
            OPEN_EXISTING, 0, nullptr);
        CHECK(holder != INVALID_HANDLE_VALUE);
        OVERLAPPED where{};
        const BOOL locked = LockFileEx(holder, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &where);
        CHECK(locked);
        Document d;
        setText(d, L"replacement text");
        CHECK(!d.save(path.c_str(), Encoding::Utf8, Newline::CrLf, &f));
        CHECK(f.reason == Reason::Write && f.code == ERROR_LOCK_VIOLATION);
        CHECK(!f.kept.empty() && readOr(f.kept) == "replacement text");
        CHECK(countTemps(dir()) == 1);
        if (locked) UnlockFileEx(holder, 0, MAXDWORD, MAXDWORD, &where);
        if (holder != INVALID_HANDLE_VALUE) CloseHandle(holder);
        CHECK(readOr(path) == "original");
        if (!f.kept.empty()) DeleteFileW(f.kept.c_str());
        CHECK(countTemps(dir()) == 0);
    }
}

// ---------------------------------------------------------------------------------------------
// H. UTF-16 LE

void utf16Tests() {
    section("H. UTF-16 LE");
    for (const Encoding enc : {Encoding::Auto, Encoding::Utf16Le}) {
        Document d;
        CHECK(writeBytes(P(L"h.txt"), std::string("\xff\xfe" "a\0\x42\x30\r\0\n\0\x3d\xd8\x00\xde", 14)));
        CHECK(d.load(P(L"h.txt").c_str(), enc));
        CHECK(d.text() == L"aあ\r\n😀" && d.encoding == Encoding::Utf16Le && d.newline == Newline::CrLf);
        CHECK(!d.dirty() && !d.substituted() && d.rows() == 2);
        CHECK(d.save(P(L"h2.txt").c_str(), Encoding::Utf16Le, Newline::CrLf));
        CHECK(readOr(P(L"h2.txt")) == readOr(P(L"h.txt")));
    }
    // BOM だけ・空文書の保存。
    {
        Document d;
        CHECK(writeBytes(P(L"h.txt"), std::string("\xff\xfe")));
        CHECK(d.load(P(L"h.txt").c_str(), Encoding::Auto) && d.length() == 0 && d.encoding == Encoding::Utf16Le);
        CHECK(d.save(P(L"h2.txt").c_str(), Encoding::Utf16Le, Newline::CrLf) && readOr(P(L"h2.txt")) == "\xff\xfe");
    }
    // 孤立サロゲートと 2 個目の BOM はそのまま往復する。
    {
        const std::string bytes("\xff\xfe\xff\xfe" "a\0\x3d\xd8" "b\0\x00\xde", 12);
        Document d;
        CHECK(writeBytes(P(L"h.txt"), bytes));
        CHECK(d.load(P(L"h.txt").c_str(), Encoding::Auto) && d.length() == 5 && !d.substituted());
        CHECK(d.save(P(L"h2.txt").c_str(), Encoding::Utf16Le, Newline::CrLf) && readOr(P(L"h2.txt")) == bytes);
    }
    // 奇数バイトは厳密読込で Invalid、置換モードで末尾が U+FFFD。
    {
        Document d;
        Failure f;
        CHECK(writeBytes(P(L"h.txt"), std::string("\xff\xfe" "a\0b", 5)));
        CHECK(!d.load(P(L"h.txt").c_str(), Encoding::Auto, false, &f) && f.reason == Reason::Invalid);
        CHECK(d.load(P(L"h.txt").c_str(), Encoding::Auto, true, &f) && d.text() == L"a\xfffd" && d.substituted());
    }
    // 改行混在の統一と、チャンク境界をまたぐ改行変換。
    {
        Document d;
        CHECK(writeBytes(P(L"h.txt"), std::string("\xff\xfe" "a\0\r\0\n\0b\0\r\0\n\0c\0\n\0", 18)));
        CHECK(d.load(P(L"h.txt").c_str(), Encoding::Auto) && d.text() == L"a\r\nb\r\nc\r\n" && d.dirty());
        Document big;
        std::wstring text(4 * 1024 * 1024 - 1, L'x');
        text += L"😀\r\n";
        text.append(4 * 1024 * 1024, L'y');
        setText(big, text);
        CHECK(big.save(P(L"h.txt").c_str(), Encoding::Utf16Le, Newline::Lf));
        CHECK(d.load(P(L"h.txt").c_str(), Encoding::Auto) && d.text() == normalize(text, Newline::Lf));
    }
    CHECK(countTemps(dir()) == 0);
}

// ---------------------------------------------------------------------------------------------
// I. 設定ファイル

void iniTests() {
    section("I. 設定ファイル");
    const auto path = P(L"settings.ini");
    // 新規は BOM なし UTF-8。
    {
        Ini ini(path);
        CHECK(ini.text(L"Editor", L"Font", L"既定") == L"既定" && ini.number(L"Editor", L"Tab", 4) == 4);
        ini.set(L"Editor", L"Font", L"ＭＳ ゴシック");
        ini.replace(L"Recent", {{L"1", L"C:\\資料\\😀.txt"}, {L"2", L"b"}});
        CHECK(ini.save());
    }
    CHECK(readOr(path) == utf8(L"[Editor]\r\nFont=ＭＳ ゴシック\r\n[Recent]\r\n1=C:\\資料\\😀.txt\r\n2=b\r\n"));
    {
        Ini ini(path);
        CHECK(ini.text(L"editor", L"FONT") == L"ＭＳ ゴシック" && ini.text(L"Recent", L"1") == L"C:\\資料\\😀.txt");
        ini.replace(L"Recent", {{L"1", L"z"}});
        ini.set(L"Editor", L"Theme", L"2");
        CHECK(ini.save());
    }
    CHECK(readOr(path) == utf8(L"[Editor]\r\nFont=ＭＳ ゴシック\r\nTheme=2\r\n[Recent]\r\n1=z\r\n"));
    // 既存の UTF-16 LE・UTF-8 BOM・CP932 を読み、次の保存で UTF-8 になる。
    for (const Encoding enc : {Encoding::Utf16Le, Encoding::Bom, Encoding::Cp932}) {
        Document d;
        setText(d, L"\r\n[Editor]\r\nFont=BIZ UDゴシック\r\nFontHeight=16\r\n");
        CHECK(d.save(path.c_str(), enc, Newline::CrLf));
        Ini ini(path);
        CHECK(ini.text(L"Editor", L"Font") == L"BIZ UDゴシック" && ini.number(L"Editor", L"FontHeight", 1) == 16);
        ini.set(L"Editor", L"FontHeight", L"20");
        CHECK(ini.save());
        CHECK(readOr(path) == utf8(L"\r\n[Editor]\r\nFont=BIZ UDゴシック\r\nFontHeight=20\r\n"));
    }
    // 空白・引用符・コメント・負数・文字列、コメントの保持。
    CHECK(writeBytes(path, "; top\n[ A ]\n; note=1\n Key = \"v v\" \nN=-1\nS=abc\nE=\n\n[B]\nk=1"));
    {
        Ini ini(path);
        CHECK(ini.text(L"A", L"Key") == L"v v" && ini.number(L"A", L"N", 5) == UINT(-1));
        CHECK(ini.number(L"A", L"S", 5) == 0 && ini.number(L"A", L"E", 5) == 5 && ini.text(L"A", L"k", L"none") == L"none");
        ini.replace(L"A", {{L"x", L"1"}});
        ini.set(L"B", L"j", L"2");
        CHECK(ini.save());
    }
    CHECK(readOr(path) == "; top\n[ A ]\n; note=1\nx=1\n\n[B]\nk=1\nj=2");
    // 読めない既存ファイルは上書きしない。
    for (const std::string& bytes : {std::string("[Editor]\r\nFont=\xff\xff\r\n"), std::string("\xfe\xff\0[", 4)}) {
        CHECK(writeBytes(path, bytes));
        Ini ini(path);
        ini.set(L"Editor", L"Theme", L"1");
        CHECK(!ini.save() && readOr(path) == bytes);
    }
    CHECK(countTemps(dir()) == 0);
}

// ---------------------------------------------------------------------------------------------
// J. 高速経路: Finder の大文字小文字対応表と SIMD 絞り込み、読み込み・保存の区間分割変換が、
//    Windows API を全体に 1 回かけた結果と一致すること。

bool ordinalMatch(View text, Pos p, View needle, bool matchCase) {
    if (p + needle.size() > text.size()) return false;
    const int n = static_cast<int>(needle.size());
    const bool same = matchCase ? text.substr(p, needle.size()) == needle
        : CompareStringOrdinal(text.data() + p, n, needle.data(), n, TRUE) == CSTR_EQUAL;
    return same && atBoundary(text, p) && atBoundary(text, p + static_cast<Pos>(needle.size()));
}

std::wstring decodeWhole(UINT cp, const std::string& bytes) {
    const int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    std::wstring out(n, L'\0');
    if (n) MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), out.data(), n);
    return out;
}

void fastPathTests() {
    section("J. Finder(大文字小文字の対応を持つ非 ASCII・長い検索語)");
    {
        // 対応する大文字・小文字を持つ文字、対応が ASCII と紛らわしい文字(ſ ı İ K)、全角英字、サロゲートペア。
        const wchar_t* const letters[] = {L"a", L"A", L"k", L"K", L"s", L"S", L"i", L"I", L"é", L"É", L"ж", L"Ж", L"ａ", L"Ａ",
            L"ß", L"ſ", L"ı", L"İ", L"K", L"σ", L"ς", L"Σ", L"あ", L"ア", L"漢", L"😀", L"𠮷", L" ", L"\r\n", L"9"};
        std::mt19937 rng(seedFor(4101));
        bool good = true;
        size_t searches = 0;
        const int trials = scaled(6000);
        for (int trial = 0; trial < trials && good; ++trial) {
            std::wstring text, needle;
            const int n = rng() % 90;
            for (int i = 0; i < n; ++i) text += letters[rng() % _countof(letters)];
            const int m = 1 + rng() % 12;
            for (int i = 0; i < m; ++i) needle += letters[rng() % _countof(letters)];
            if (rng() % 3 == 0 && text.size() > needle.size()) {     // 検索語を本文から取り、大文字小文字を入れ替える
                const size_t at = rng() % (text.size() - needle.size());
                needle = text.substr(at, needle.size());
                CharUpperBuffW(needle.data(), static_cast<DWORD>(needle.size()));
                if (rng() % 2) CharLowerBuffW(needle.data(), static_cast<DWORD>(needle.size()));
            }
            const bool matchCase = rng() % 4 == 0;
            Finder finder(needle, matchCase);
            for (Pos from = 0; from <= text.size() + 1 && good; from += 1 + rng() % 3, ++searches) {
                Pos expected = absent;
                for (Pos q = from; q + needle.size() <= text.size(); ++q) if (ordinalMatch(text, q, needle, matchCase)) { expected = q; break; }
                good = finder.next(text, from) == expected;
                Pos back = absent;
                if (from && text.size() >= needle.size()) {
                    for (Pos q = std::min<Pos>(from - 1, static_cast<Pos>(text.size() - needle.size()));; --q) {
                        if (ordinalMatch(text, q, needle, matchCase)) { back = q; break; }
                        if (!q) break;
                    }
                }
                good = good && finder.prior(text, from) == back;
            }
            good = good && finder.matches(needle);
        }
        CHECK(good);
        info("%zu 回の検索を CompareStringOrdinal の素朴実装と比較", searches);

        // 8 単位ずつの絞り込みと端数処理の境界: 一致位置と本文の長さを 1 単位ずつずらす。
        bool edges = true;
        for (const wchar_t* word : {L"x", L"xy", L"xyzzy", L"日本語のテキスト", L"Straße"}) {
            const std::wstring needle = word;
            for (int caseMode = 0; caseMode < 2; ++caseMode) {
                Finder finder(needle, caseMode != 0);
                for (size_t before = 0; before < 40 && edges; ++before) for (size_t after = 0; after < 20 && edges; ++after) {
                    const std::wstring text = std::wstring(before, L'-') + needle + std::wstring(after, L'-');
                    edges = finder.next(text, 0) == before && finder.prior(text, static_cast<Pos>(text.size())) == before &&
                        finder.next(text, static_cast<Pos>(before) + 1) == absent;
                }
            }
        }
        CHECK(edges);
    }

    section("J. 読み込み(UTF-8 / CP932 の区間分割デコード)");
    {
        std::mt19937 rng(seedFor(4102));
        auto randomBytes = [&](size_t target, int flavor) {
            std::string out(1, 'a');     // BOM や UTF-16 と誤認されない先頭
            auto ascii = [&](size_t n) { for (size_t i = 0; i < n; ++i) { char c = static_cast<char>(rng() % 127); if (c == '\r' || c == '\n') c = ' '; out += c; } };
            while (out.size() < target) {
                // flavor 0: 何でも(ほぼ不正)。1: 正しい CP932 が中心。2: 正しい UTF-8 が中心。
                static const int sjisKinds[] = {0, 1, 2, 9, 9, 9}, utf8Kinds[] = {0, 1, 4, 4};
                const bool spoil = flavor && rng() % 400 == 0;
                switch (flavor == 0 || spoil ? rng() % 10 : flavor == 1 ? sjisKinds[rng() % _countof(sjisKinds)] : utf8Kinds[rng() % _countof(utf8Kinds)]) {
                case 0: ascii(1 + rng() % 40); break;
                case 1: ascii(14 + rng() % 6); break;                                   // 区間をつなぐ長さの前後(14〜19)
                case 2: { static const char* const words[] = {"\x93\xfa\x96\x7b\x8c\xea", "\x83\x5c", "\x95\x5c", "\xb1\xb2\xb3", "\x81\x40", "\x8f\x5c\x95\x5c"};
                    out += words[rng() % _countof(words)]; break; }                     // 正しい CP932(後続バイトが ASCII の範囲のものを含む)
                case 3: { const int n = 1 + rng() % 3; for (int i = 0; i < n; ++i) {    // 先行バイト + 任意の後続バイト
                    out += static_cast<char>(rng() % 2 ? 0x81 + rng() % 0x1f : 0xe0 + rng() % 0x1d);
                    char t = static_cast<char>(rng() % 256); if (t == '\r' || t == '\n') t = 0x40; out += t; } break; }
                case 4: { static const char* const words[] = {"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", "\xc3\xa9", "\xf0\x9f\x98\x80", "\xef\xbd\xb1", "\xe3\x80\x80"};
                    out += words[rng() % _countof(words)]; break; }                     // 正しい UTF-8
                case 9: { const int n = 1 + rng() % 30; for (int i = 0; i < n; ++i) {   // 第一水準の漢字(後続バイトは ASCII の範囲にもなる)
                    out += static_cast<char>(0x89 + rng() % 0x0f);
                    const int t = rng() % 188; out += static_cast<char>(t < 63 ? 0x40 + t : 0x80 + (t - 63)); } break; }
                case 5: out += static_cast<char>(0x80 + rng() % 0x80); break;           // 単独の高位バイト
                case 6: out += "\xe6\x97"; break;                                       // 途中で切れた UTF-8
                case 7: out += "\xed\xa0\x80"; break;                                   // サロゲートを符号化した不正な UTF-8
                default: out += std::string(1 + rng() % 3, static_cast<char>(rng() % 256 == '\n' ? 'x' : rng() % 256)); for (char& c : out) if (c == '\r' || c == '\n') c = ' '; break;
                }
            }
            return out;
        };
        bool good = true;
        int valid8 = 0, valid932 = 0, invalid = 0, files = 0;
        const int trials = scaled(1500);
        for (int trial = 0; trial < trials + 24 && good; ++trial, ++files) {
            const bool large = trial >= trials;      // 64K を超える区間の打ち切りを通す
            const std::string bytes = randomBytes(large ? 150000 + rng() % 100000 : 1 + rng() % 400, large ? 1 + trial % 2 : rng() % 3);
            if (!writeBytes(P(L"fast.txt"), bytes)) { good = false; break; }
            const std::wstring as8 = decodeWhole(CP_UTF8, bytes), as932 = decodeWhole(932, bytes);
            valid8 += !as8.empty(); valid932 += !as932.empty(); invalid += as8.empty() && as932.empty();
            const struct { Encoding requested; const std::wstring* expected; Encoding found; } cases[] = {
                {Encoding::Utf8, &as8, Encoding::Utf8}, {Encoding::Cp932, &as932, Encoding::Cp932},
                {Encoding::Auto, !as8.empty() ? &as8 : &as932, !as8.empty() ? Encoding::Utf8 : Encoding::Cp932}};
            for (const auto& c : cases) {
                Document doc;
                Failure failure;
                const bool loaded = doc.load(P(L"fast.txt").c_str(), c.requested, false, &failure);
                if (c.expected->empty()) good = good && !loaded && failure.reason == Reason::Invalid;
                else {
                    good = good && loaded && doc.text() == *c.expected && doc.encoding == c.found && indexConsistent(doc);
                    if (good && trial % 16 == 0) {      // 切り詰めた直後のバッファへの編集
                        std::vector<Edit> edits;
                        edits.push_back({doc.length(), 0, std::wstring(5000, L'z')});
                        doc.edit(std::move(edits), 0, 0);
                        good = doc.text() == *c.expected + std::wstring(5000, L'z') && indexConsistent(doc);
                    }
                }
                if (!good) info("不一致: trial=%d requested=%d size=%zu", trial, static_cast<int>(c.requested), bytes.size());
            }
        }
        CHECK(good);
        CHECK(valid8 > 200 && valid932 > 200 && invalid > 200);
        info("%d ファイル(UTF-8 として正 %d / CP932 として正 %d / どちらも不正 %d)を MultiByteToWideChar 一括変換と比較", files, valid8, valid932, invalid);
    }

    section("J. 保存(UTF-8 / CP932 の区間分割エンコード)");
    {
        std::mt19937 rng(seedFor(4103));
        const wchar_t* const words[] = {L"plain ASCII text ", L"x", L"日本語", L"ｱｲｳ", L"　", L"①", L"é", L"€", L"😀", L"𠮷",
            L"\xd83d", L"\xde00", L"\xfffd", L"~\\", L"表ソ十"};
        bool good = true;
        int lossy = 0, exact = 0;
        const int trials = scaled(1200);
        for (int trial = 0; trial < trials + 6 && good; ++trial) {
            const bool large = trial >= trials;
            std::wstring text;
            const size_t target = large ? 200000 + rng() % 100000 : rng() % 300;
            const int range = rng() % 3 == 0 ? 6 : static_cast<int>(_countof(words));     // 3 回に 1 回は CP932 で表せる文字だけ
            while (text.size() < target) {
                if (rng() % 4 == 0) text.append(13 + rng() % 8, L'-');                     // 区間をつなぐ長さの前後
                else text += words[rng() % range];
            }
            Document doc;
            setText(doc, text);
            const int n = static_cast<int>(text.size());
            std::string utf8(WideCharToMultiByte(CP_UTF8, 0, text.data(), n, nullptr, 0, nullptr, nullptr), '\0');
            if (!utf8.empty()) WideCharToMultiByte(CP_UTF8, 0, text.data(), n, utf8.data(), static_cast<int>(utf8.size()), nullptr, nullptr);
            good = doc.save(P(L"fast-out.txt").c_str(), Encoding::Utf8, doc.newline) && readOr(P(L"fast-out.txt")) == utf8;
            BOOL lost = FALSE;
            std::string sjis(WideCharToMultiByte(932, WC_NO_BEST_FIT_CHARS, text.data(), n, nullptr, 0, nullptr, &lost), '\0');
            if (!sjis.empty()) WideCharToMultiByte(932, WC_NO_BEST_FIT_CHARS, text.data(), n, sjis.data(), static_cast<int>(sjis.size()), nullptr, &lost);
            Failure failure;
            const bool saved = doc.save(P(L"fast-out.txt").c_str(), Encoding::Cp932, doc.newline, &failure);
            if (lost) { ++lossy; good = good && !saved && failure.reason == Reason::Unmappable && readOr(P(L"fast-out.txt")) == utf8; }
            else { ++exact; good = good && saved && readOr(P(L"fast-out.txt")) == sjis; }
            if (!good) info("不一致: trial=%d units=%zu", trial, text.size());
        }
        CHECK(good);
        CHECK(lossy > 20 && exact > 20);
        info("CP932 で表せる %d 文書 / 表せない %d 文書を WideCharToMultiByte 一括変換と比較", exact, lossy);
    }

    section("J. 全置換(改行を含まない置換はバッファ内で書き換える)");
    {
        // 伸びる・縮む・同じ長さ・削除、行頭や行末・文書の先頭末尾の一致、改行を含む置換(複製経路)を混ぜる。
        std::mt19937 rng(seedFor(4104));
        const wchar_t* const parts[] = {L"ab", L"abab", L"x", L"-", L"日本", L"😀", L"\t", L"", L"ab ab", L"zz"};
        const wchar_t* const needles[] = {L"ab", L"x", L"日本", L"b", L"ab ab", L"😀"};
        const wchar_t* const replacements[] = {L"", L"Q", L"ab", L"xy", L"日本語のテキスト", L"abcdefgh", L"a\r\nb"};
        bool good = true;
        int inPlace = 0, copied = 0;
        const int trials = scaled(1500);
        for (int trial = 0; trial < trials && good; ++trial) {
            const std::wstring eol = trial % 3 == 0 ? L"\n" : L"\r\n";
            std::wstring text;
            const int lines = rng() % 40;
            for (int line = 0; line < lines; ++line) {
                const int n = rng() % 12;
                for (int i = 0; i < n; ++i) text += parts[rng() % _countof(parts)];
                if (line + 1 < lines || rng() % 2) text += eol;
            }
            const std::wstring needle = needles[rng() % _countof(needles)];
            std::wstring replacement = replacements[rng() % _countof(replacements)];
            if (replacement.find(L'\n') != std::wstring::npos) { replacement = L"a" + eol + L"b"; ++copied; } else ++inPlace;
            std::wstring expected;
            Pos hits = 0;
            for (Pos p = 0; p < text.size();) {
                if (ordinalMatch(text, p, needle, true)) { expected += replacement; p += static_cast<Pos>(needle.size()); ++hits; }
                else expected += text[p++];
            }
            Document doc, reference;
            setText(doc, text);
            setText(reference, expected);
            doc.newline = reference.newline = eol.size() == 1 ? Newline::Lf : Newline::CrLf;
            const uint64_t version = doc.textVersion();
            const Pos count = doc.replaceAll(Finder(needle, true), replacement, 0);
            good = count == hits && doc.text() == (hits ? View(expected) : View(text)) && indexConsistent(doc);
            if (hits && expected != text) {
                good = good && doc.longestUnits() == reference.longestUnits() && doc.textVersion() != version &&
                    doc.lastLineEdit().newEndRow == 0 && doc.canUndo();
                good = good && doc.undo() != absent && doc.text() == text && indexConsistent(doc);
                good = good && doc.redo() != absent && doc.text() == expected && indexConsistent(doc);
            }
            if (!good) info("不一致: trial=%d", trial);
        }
        CHECK(good);
        CHECK(inPlace > 100 && copied > 100);
        info("%d 試行(バッファ内 %d / 複製 %d)を素朴な置換と比較", trials, inPlace, copied);
    }
}

// ---------------------------------------------------------------------------------------------
// K. ファイルの記録(Stamp): 読み込み・保存した時点の更新日時とサイズ

bool setWriteTime(const std::wstring& path, uint64_t ticks) {
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const FILETIME time{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    const bool ok = SetFileTime(h, nullptr, nullptr, &time) != 0;
    return CloseHandle(h) && ok;
}

void stampTests() {
    section("K. ファイルの記録");
    const auto path = P(L"stamp.txt");
    const auto current = [&](Stamp& now) { return stampOf(path.c_str(), now); };
    Stamp now;
    {
        Document d;
        CHECK(!d.stamp().exists);
        CHECK(writeBytes(path, "one\r\n"));
        CHECK(d.load(path.c_str(), Encoding::Auto));
        CHECK(current(now) && now.exists && now.size == 5 && now.written != 0 && now == d.stamp());
        // 外部でサイズが変わる。
        CHECK(writeBytes(path, "one\r\ntwo\r\n"));
        CHECK(current(now) && now.exists && now != d.stamp());
        // 失敗した読み込みは記録を変えない。
        const Stamp before = d.stamp();
        CHECK(!d.load(P(L"stamp-missing.txt").c_str(), Encoding::Auto) && d.stamp() == before);
        // 読み込み直すと一致する。
        CHECK(d.load(path.c_str(), Encoding::Auto) && current(now) && now == d.stamp());
        // サイズが同じでも更新日時が変われば違いになる。
        CHECK(setWriteTime(path, d.stamp().written + 20000000));
        CHECK(current(now) && now.size == d.stamp().size && now != d.stamp());
        // 保存すると、保存後のファイルと一致する。
        setText(d, L"three");
        CHECK(d.save(path.c_str(), Encoding::Utf8, Newline::CrLf));
        CHECK(current(now) && now.size == 5 && now == d.stamp());
        // 失敗した保存は記録を変えない。
        const Stamp saved = d.stamp();
        CHECK(!d.save(P(L"nodir-stamp\\x.txt").c_str(), Encoding::Utf8, Newline::CrLf) && d.stamp() == saved);
        // 別のファイルへ保存すると、そのファイルの記録になる。
        const auto other = P(L"stamp-other.txt");
        setText(d, L"three plus");
        CHECK(d.save(other.c_str(), Encoding::Utf8, Newline::CrLf));
        Stamp otherNow;
        CHECK(stampOf(other.c_str(), otherNow) && otherNow == d.stamp() && d.stamp().size == 10);
        // 直接上書き経路(ハードリンク)でも一致する。
        const auto link = P(L"stamp-link.txt");
        if (CreateHardLinkW(link.c_str(), other.c_str(), nullptr)) {
            setText(d, L"linked");
            CHECK(d.save(other.c_str(), Encoding::Utf8, Newline::CrLf));
            CHECK(stampOf(other.c_str(), otherNow) && otherNow == d.stamp() && d.stamp().size == 6);
        } else {
            SKIP("ハードリンクを作れないため、直接上書き経路の記録は未確認");
        }
        d.clear();
        CHECK(!d.stamp().exists);
    }
    // 他のハンドルが共有なしで開いていても調べられる(読み込みはできない)。
    {
        Document d;
        CHECK(d.load(path.c_str(), Encoding::Auto));
        HANDLE holder = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(holder != INVALID_HANDLE_VALUE);
        CHECK(current(now) && now == d.stamp());
        Document blocked;
        CHECK(!blocked.load(path.c_str(), Encoding::Auto));
        CloseHandle(holder);
    }
    // 無いファイル・無いフォルダは「無い」と分かる。フォルダそのものは調べられない。
    {
        CHECK(DeleteFileW(path.c_str()));
        CHECK(current(now) && !now.exists);
        CHECK(stampOf(P(L"nodir-stamp\\x.txt").c_str(), now) && !now.exists);
        now.exists = true;
        CHECK(!stampOf(dir().c_str(), now) && !now.exists);
    }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    initConsole();
    std::wstring only;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg.rfind(L"only=", 0) == 0) only = arg.substr(5);
        else if (arg.rfind(L"seed=", 0) == 0) baseSeed = std::wcstoul(arg.c_str() + 5, nullptr, 10);
        else if (arg.rfind(L"scale=", 0) == 0) scalePercent = std::wcstoul(arg.c_str() + 6, nullptr, 10);
        else { std::printf("unknown argument: %ls\n", arg.c_str()); return 2; }
    }
    std::printf("test_document: seed=%u scale=%u%%\n", baseSeed, scalePercent);
    TempDir scratch(L"document");
    if (!CHECK(scratch.ok())) return summary("test_document");
    temp = &scratch;
    try {
        if (only.empty() || only == L"load") loadTests();
        if (only.empty() || only == L"save") saveTests();
        if (only.empty() || only == L"fuzz") { documentFuzz(); finderFuzz(); }
        if (only.empty() || only == L"limits") limitTests();
        if (only.empty() || only == L"known") knownIssues();
        if (only.empty() || only == L"reasons") failureTests();
        if (only.empty() || only == L"utf16") utf16Tests();
        if (only.empty() || only == L"ini") iniTests();
        if (only.empty() || only == L"fast") fastPathTests();
        if (only.empty() || only == L"stamp") stampTests();
    } catch (const std::exception& e) {
        CHECK(!"予期しない例外");
        info("例外: %s", e.what());
    }
    temp = nullptr;
    CHECK(scratch.cleanup());
    return summary("test_document");
}
