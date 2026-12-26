#include "app.h"

#include <commctrl.h>
#include <imm.h>
#include <usp10.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <cwctype>
#include <stdexcept>

using namespace pad;

namespace {

enum Color { Paper, Ink, Current, Selection, SelectedInk, Margin, MarginInk, Marks };
constexpr COLORREF accent[] = {RGB(0, 113, 115), RGB(118, 200, 190), RGB(119, 191, 230)};
constexpr COLORREF palette[][8] = {
    {RGB(255,255,255), RGB(0,0,0), RGB(242,247,255), RGB(0,120,215), RGB(255,255,255), RGB(240,240,240), RGB(102,102,102), RGB(160,160,160)},
    {RGB(30,30,30), RGB(212,212,212), RGB(40,40,40), RGB(38,79,120), RGB(255,255,255), RGB(37,37,38), RGB(133,133,133), RGB(85,85,85)},
    {RGB(12,20,36), RGB(224,230,240), RGB(22,34,56), RGB(43,76,126), RGB(255,255,255), RGB(16,27,46), RGB(110,130,166), RGB(62,82,117)}
};

// Comment, String, Keyword for each theme; a profile may replace any of them.
constexpr COLORREF syntaxPalette[][3] = {
    {RGB(0,128,0), RGB(163,21,21), RGB(0,0,255)},
    {RGB(106,153,85), RGB(206,145,120), RGB(86,156,214)},
    {RGB(120,170,130), RGB(230,180,130), RGB(119,191,230)}
};
// Rows are coloured up to this many units; the rest of a longer row is drawn plain, so that painting a
// very long line costs the same as before.
constexpr Pos syntaxLimit = 65536;

// "RRGGBB", with or without a leading #.
bool parseColor(const std::wstring& value, COLORREF& color) {
    const wchar_t* hex = value.c_str() + (value.starts_with(L'#') ? 1 : 0);
    wchar_t* end = nullptr;
    if (wcslen(hex) != 6) return false;
    const unsigned long rgb = wcstoul(hex, &end, 16);
    if (end != hex + 6) return false;
    color = RGB(rgb >> 16, rgb >> 8, rgb);
    return true;
}

bool wordUnit(wchar_t c) {
    return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') ||
        c == L'_' || c == L'#' || c == L'@' || c == L'$' || (c >= 0x80 && iswalnum(c));
}

// The kind of each unit of one row, by the profile's rules, given the state the row begins in. Returns the
// state the next row begins in. kinds may be null when only that state is wanted.
SyntaxState classify(const Profile& rules, View row, SyntaxState state, std::vector<Kind>* kinds) {
    const size_t size = row.size();
    if (kinds) kinds->assign(size, Kind::Plain);
    auto mark = [&](size_t from, size_t to, Kind kind) {
        if (kinds) std::fill(kinds->begin() + from, kinds->begin() + to, kind);
    };
    auto at = [&](size_t i, const std::wstring& text) { return !text.empty() && row.compare(i, text.size(), text) == 0; };
    auto word = [&](wchar_t c) { return wordUnit(c) || (!rules.wordChars.empty() && rules.wordChars.find(c) != std::wstring::npos); };
    auto tagName = [&](size_t i) {
        while (i < size && (wordUnit(row[i]) || row[i] == L'-' || row[i] == L':')) ++i;
        return i;
    };
    auto embeds = [&](View name) {
        return std::any_of(rules.embed.begin(), rules.embed.end(), [&](const std::wstring& tag) {
            return CompareStringOrdinal(name.data(), static_cast<int>(name.size()), tag.c_str(), -1, TRUE) == CSTR_EQUAL;
        });
    };
    // mode is syntaxCode, syntaxTag or a block; embedded is kept beside it.
    bool embedded = (state & syntaxEmbedded) != 0;
    SyntaxState mode = state & ~syntaxEmbedded;
    if (mode == syntaxCode && !rules.tags) {
        const Kind whole = at(0, rules.heading) ? Kind::Keyword : at(0, rules.blockquote) ? Kind::Comment : Kind::Plain;
        if (whole != Kind::Plain) {
            mark(0, size, whole);
            return state;
        }
    }
    for (size_t i = 0; i < size;) {
        if (mode >= syntaxBlock) {
            const auto& block = rules.blocks[mode - syntaxBlock];
            const size_t close = row.find(block.close, i);
            const size_t end = close == View::npos ? size : close + block.close.size();
            mark(i, end, block.kind);
            if (close != View::npos) mode = syntaxCode;
            i = end;
            continue;
        }
        // With tags, the rules for code apply only inside the content of an embed tag; elsewhere a block
        // must open with "<" (a comment of the markup itself).
        const bool code = mode == syntaxCode && (!rules.tags || embedded);
        const wchar_t c = row[i];
        size_t end = i + 1;
        if (mode == syntaxCode) {
            size_t n = 0;
            while (n < rules.blocks.size() && !(at(i, rules.blocks[n].open) && (code || rules.blocks[n].open.front() == L'<'))) ++n;
            if (n < rules.blocks.size()) {
                end = i + rules.blocks[n].open.size();
                mark(i, end, rules.blocks[n].kind);
                mode = static_cast<SyntaxState>(syntaxBlock + n);
                i = end;
                continue;
            }
        }
        auto opens = [&](size_t from) {
            return std::any_of(rules.lineComments.begin(), rules.lineComments.end(), [&](const std::wstring& text) { return at(from, text); }) ||
                std::any_of(rules.blocks.begin(), rules.blocks.end(), [&](const Profile::Block& block) { return at(from, block.open); });
        };
        const size_t strong = !code ? rules.strong.size() : static_cast<size_t>(
            std::find_if(rules.strong.begin(), rules.strong.end(), [&](const std::wstring& text) { return at(i, text); }) - rules.strong.begin());
        if (code && embedded && c == L'<' && end < size && row[end] == L'/' && embeds(row.substr(end + 1, tagName(end + 1) - end - 1))) {
            end = tagName(end + 1);
            mark(i + 2, end, Kind::Keyword);
            embedded = false;
            mode = syntaxTag;
        } else if (code && std::any_of(rules.lineComments.begin(), rules.lineComments.end(), [&](const std::wstring& text) { return at(i, text); })) {
            mark(i, size, Kind::Comment);
            break;
        } else if (rules.tags && mode == syntaxCode && !embedded) {
            // Text between tags is plain. "<" opens a tag only when a name, "/", "!" or "?" follows.
            const wchar_t next = c == L'<' && end < size ? row[end] : 0;
            const bool opening = next < 0x80 && iswalpha(next);
            if (opening || next == L'/' || next == L'!' || next == L'?') {
                const size_t name = opening ? end : end + 1;
                end = tagName(name);
                mark(name, end, Kind::Keyword);
                mode = syntaxTag;
                embedded = opening && embeds(row.substr(name, end - name));
            }
        } else if (rules.tags && mode == syntaxTag && c == L'>') {
            mode = syntaxCode;
        } else if (rules.quotes.find(c) != std::wstring::npos && (code || mode == syntaxTag)) {
            while (end < size && row[end] != c) end += rules.escape && row[end] == rules.escape ? 2 : 1;
            end = std::min(end + 1, size);
            mark(i, end, Kind::String);
        } else if (strong < rules.strong.size()) {
            const std::wstring& sign = rules.strong[strong];
            const size_t close = row.find(sign, i + sign.size());
            end = i + sign.size();
            if (close != View::npos && close > end) {
                end = close + sign.size();
                mark(i, end, Kind::Strong);
            }
        } else if (code && word(c)) {
            while (end < size && word(row[end]) && !opens(end)) ++end;
            wchar_t folded[64];
            View found = row.substr(i, end - i);
            if (!rules.keywordCase && found.size() <= _countof(folded)) {
                std::copy(found.begin(), found.end(), folded);
                CharLowerBuffW(folded, static_cast<DWORD>(found.size()));
                found = View(folded, found.size());
            }
            if (std::binary_search(rules.keywords.begin(), rules.keywords.end(), found,
                [](View a, View b) { return a < b; })) mark(i, end, Kind::Keyword);
        }
        i = end;
    }
    return static_cast<SyntaxState>(mode | (embedded ? syntaxEmbedded : 0));
}

// The state row begins in. Looks back over at most syntaxReach units of text and takes the row it starts
// from to begin as code, so a comment opened further back than that is not seen.
SyntaxState entryState(App& a, Pos row) {
    constexpr Pos syntaxReach = 262144;
    if (!a.profile.multiline()) return syntaxCode;
    const Pos top = a.doc.start(row);
    Pos from = a.doc.rowAt(top > syntaxReach ? top - syntaxReach : 0);
    SyntaxState state = syntaxCode;
    if (a.syntaxVersion == a.doc.textVersion() && a.syntaxRow <= row && a.syntaxRow >= from) {
        from = a.syntaxRow;
        state = a.syntaxState;
    }
    for (; from < row; ++from) state = classify(a.profile, a.doc.line(from).substr(0, syntaxLimit), state, nullptr);
    a.syntaxVersion = a.doc.textVersion();
    a.syntaxRow = row;
    a.syntaxState = state;
    return state;
}

// Whether the font puts any ink on c. A font may round a glyph out of its own cell at some sizes (the
// underscore of BIZ UDGothic at 12 and 20 pixels), and GDI then draws nothing of it.
bool inked(HDC reference, HFONT font, wchar_t c, int width, int height) {
    HDC dc = CreateCompatibleDC(reference);
    HBITMAP bitmap = dc ? CreateCompatibleBitmap(reference, width, height) : nullptr;
    bool found = true;
    if (bitmap) {
        const auto oldBitmap = SelectObject(dc, bitmap);
        const auto oldFont = SelectObject(dc, font);
        const RECT area{0, 0, width, height};
        FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(0, 0, 0));
        TextOutW(dc, 0, 0, &c, 1);
        found = false;
        for (int y = 0; y < height && !found; ++y)
            for (int x = 0; x < width && !found; ++x) found = GetPixel(dc, x, y) != RGB(255, 255, 255);
        SelectObject(dc, oldFont);
        SelectObject(dc, oldBitmap);
        DeleteObject(bitmap);
    }
    if (dc) DeleteDC(dc);
    return found;
}

void fill(HDC dc, int left, int top, int right, int bottom, HBRUSH brush) {
    if (left >= right || top >= bottom) return;
    const RECT rect{left, top, right, bottom};
    FillRect(dc, &rect, brush);
}

int grid(const App& a, Pos col) {
    return static_cast<int>(std::clamp<int64_t>(a.origin() + (int64_t(col) - a.scrollX) * a.cell, -50000, 50000));
}

// Writes value in decimal and returns the number of digits.
int decimal(wchar_t (&out)[16], Pos value) {
    wchar_t reversed[16];
    int n = 0;
    do reversed[n++] = static_cast<wchar_t>(L'0' + value % 10); while (value /= 10);
    for (int i = 0; i < n; ++i) out[i] = reversed[n - 1 - i];
    return n;
}

void fallbackGlyph(HDC dc, int x, int y, View glyph, const RECT& clip) {
    SCRIPT_STRING_ANALYSIS analysis = nullptr;
    if (SUCCEEDED(ScriptStringAnalyse(dc, glyph.data(), static_cast<int>(glyph.size()), 16,
        -1, SSA_GLYPHS | SSA_FALLBACK | SSA_LINK, 0, nullptr, nullptr, nullptr, nullptr, nullptr, &analysis))) {
        ScriptStringOut(analysis, x, y, ETO_CLIPPED, &clip, 0, 0, FALSE);
        ScriptStringFree(&analysis);
    } else {
        ExtTextOutW(dc, x, y, ETO_CLIPPED, &clip, glyph.data(), static_cast<UINT>(glyph.size()), nullptr);
    }
}

// Draws the mark of a tab, a space, a full-width space or a line end (c is a tab, a space, U+3000 or a line
// feed) as a shape in the cell at x, so that it looks the same whatever glyphs the text font has.
void drawMark(const App& a, HDC dc, wchar_t c, int x, int y, COLORREF color) {
    if (x < a.origin()) return;
    const HBRUSH brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, color);
    const int top = y + a.textTop, height = a.textFont.height, cell = a.cell;
    const int stroke = std::max(1, height / 14), head = std::max(2, cell / 3);
    const int midX = x + cell / 2 - stroke / 2, midY = top + height / 2 - stroke / 2;
    auto box = [&](int left, int up, int right, int down) { fill(dc, left, up, right, down, brush); };
    if (c == L' ') {
        const int dot = std::max(2, height / 8);
        const int left = x + (cell - dot) / 2, up = top + (height - dot) / 2;
        box(left, up, left + dot, up + dot);
    } else if (c == L'　') {
        const int inset = std::max(2, cell / 4);
        const int left = x + inset, right = x + 2 * cell - inset, up = top + height / 5, down = top + height - height / 5;
        box(left, up, right, up + stroke);
        box(left, down - stroke, right, down);
        box(left, up, left + stroke, down);
        box(right - stroke, up, right, down);
    } else if (c == L'\t') {
        const int left = x + std::max(1, cell / 6), tip = x + cell - std::max(1, cell / 6);
        box(left, midY, tip, midY + stroke);
        for (int i = 1; i <= head; ++i) {
            box(tip - i - stroke, midY - i, tip - i, midY - i + stroke);
            box(tip - i - stroke, midY + i, tip - i, midY + i + stroke);
        }
    } else {
        const int up = top + height / 4, tip = top + height - height / 6;
        box(midX, up, midX + stroke, tip);
        for (int i = 1; i <= head; ++i) {
            box(midX - i, tip - i - stroke, midX - i + stroke, tip - i);
            box(midX + i, tip - i - stroke, midX + i + stroke, tip - i);
        }
    }
}

// kinds holds the kind of each unit of the row from its start, or is null when nothing is coloured.
void drawLine(App& a, HDC dc, const DisplayLine& display, Pos caretRow, int y, const std::vector<Kind>* kinds) {
    const Pos row = display.row;
    const Pos start = display.start;
    const View line = a.doc.text().substr(start, display.end - start);
    const Pos phase = static_cast<Pos>(display.column % a.tab);
    const bool activeBlock = a.block.active && row >= a.block.top() && row <= a.block.bottom() && a.block.right() >= display.column;
    const bool activeNormal = !a.block.active && a.selected();
    const Pos blockLeft = a.block.left() > display.column ? static_cast<Pos>(a.block.left() - display.column) : 0;
    const Pos blockRight = activeBlock ? static_cast<Pos>(a.block.right() - display.column) : 0;
    const RECT clip{a.origin(), y, a.area.right, y + a.lineHeight};
    if (a.current && caretRow == row) fill(dc, a.gutter, y, a.area.right, y + a.lineHeight, a.brushes[Current]);

    const Pos kindBase = start - a.doc.start(row);

    wchar_t run[256];
    int widths[256];
    int used = 0, runX = 0;
    COLORREF runColor = 0;
    bool runBold = false, boldSelected = false;
    auto useBold = [&](bool bold) {
        if (bold == boldSelected || !a.boldFont) return;
        SelectObject(dc, bold ? a.boldFont : a.textFont.handle);
        boldSelected = bold;
    };
    auto flush = [&] {
        if (!used) return;
        useBold(runBold);
        SetTextColor(dc, runColor);
        ExtTextOutW(dc, runX, y + a.textTop, ETO_CLIPPED, &clip, run, used, widths);
        used = 0;
    };

    // Stands in for a glyph that is a line along the bottom or the top of its cell and that the font lost.
    auto rule = [&](bool atTop, int left, int right, COLORREF color) {
        const int thick = std::max(1, a.textFont.height / 20);
        const int top = atTop ? y + a.textTop : y + a.textTop + a.textFont.height - thick;
        SetDCBrushColor(dc, color);
        fill(dc, std::max(left, a.origin()), top, std::min<int>(right, a.area.right), top + thick, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    };

    Pos col;
    Pos p = offsetAt(line, a.scrollX + phase, a.tab, false, &col, phase);
    col -= phase;
    for (; p < line.size();) {
        const Pos width = cellWidth(line[p], col + phase, a.tab);
        const Pos after = step(line, p);
        const Pos next = col + width;
        if (next <= a.scrollX) { p = after; col = next; continue; }
        if (col >= a.scrollX + static_cast<Pos>(a.pageCols()) + 1) break;
        const int x = grid(a, col);
        const int right = grid(a, next);
        const wchar_t c = line[p];
        const bool tabChar = c == L'\t';
        const bool ordinarySelected = activeNormal && start + p >= a.lo() && start + p < a.hi();
        const bool blockSelected = activeBlock && col >= blockLeft && next <= blockRight && blockLeft < blockRight;
        const bool selected = ordinarySelected || blockSelected;
        if (selected || (activeBlock && tabChar && col < blockRight && next > blockLeft)) {
            flush();
            const int leftEdge = selected ? x : grid(a, std::max(col, blockLeft));
            const int rightEdge = selected ? right : grid(a, std::min(next, blockRight));
            fill(dc, std::max(leftEdge, a.origin()), y, rightEdge, y + a.lineHeight, a.brushes[Selection]);
        }

        // Blanks are marked with shapes; control characters with the glyphs of their names.
        const bool shape = (tabChar && a.tabs) || (c == L' ' && a.spaces) || (c == L'　' && a.fullSpaces);
        const wchar_t mark = c < 32 && !tabChar ? static_cast<wchar_t>(0x2400 + c) : 0;
        const Kind kind = kinds && kindBase + p < kinds->size() ? (*kinds)[kindBase + p] : Kind::Plain;
        const COLORREF ink = selected ? a.colors[SelectedInk] : kind == Kind::Plain || kind == Kind::Strong ? a.colors[Ink] : a.syntax[static_cast<int>(kind) - 1];
        const bool bold = kind == Kind::Strong || (kind == Kind::Keyword && a.profile.keywordBold);
        if (tabChar || shape) {
            flush();
            if (shape) drawMark(a, dc, c, x, y, a.colors[selected ? SelectedInk : Marks]);
        }
        else if (after - p == 2 || (c >= 0x100 && c < 0x3000 && !mark)) {
            flush();
            useBold(bold);
            SetTextColor(dc, ink);
            const RECT cellRect{std::max(x, a.origin()), y, std::min<int>(right, a.area.right), y + a.lineHeight};
            fallbackGlyph(dc, x, y + a.textTop, line.substr(p, after - p), cellRect);
            if (a.lostOverline && c == L'‾') rule(true, x, right, ink);
        } else {
            const COLORREF color = mark && !selected ? a.colors[Marks] : ink;
            const bool heavy = bold && !mark;
            if (used && (used == _countof(run) || color != runColor || heavy != runBold)) flush();
            if (!used) { runX = x; runColor = color; runBold = heavy; }
            run[used] = mark ? mark : c;
            widths[used++] = static_cast<int>(width) * a.cell;
            if (a.lostUnderscore && (c == L'_' || c == L'＿')) rule(false, x, right, color);
            if (a.lostOverline && c == L'￣') rule(true, x, right, color);
        }
        p = after;
        col = next;
    }
    flush();
    useBold(false);
    const int x = grid(a, col);
    if (display.last && p == line.size() && activeBlock && blockRight > col && blockLeft < blockRight) {
        fill(dc, std::max(a.origin(), grid(a, std::max(col, blockLeft))), y,
            std::min<int>(a.area.right, grid(a, blockRight)), y + a.lineHeight, a.brushes[Selection]);
    }
    if (activeBlock && a.block.left() == a.block.right() && blockLeft >= a.scrollX && (display.last || blockLeft < col)) {
        const int bx = grid(a, blockLeft);
        if (bx < a.area.right) fill(dc, bx, y + 2, bx + 1, y + a.lineHeight - 2, a.brushes[MarginInk]);
    }
    if (!display.last || p != line.size()) return;
    const bool selectedBreak = activeNormal && row + 1 < a.doc.rows() && a.doc.end(row) >= a.lo() && a.doc.end(row) < a.hi();
    if (selectedBreak) fill(dc, std::max(a.origin(), x), y, x + a.cell, y + a.lineHeight, a.brushes[Selection]);
    SetTextColor(dc, a.colors[selectedBreak ? SelectedInk : Marks]);
    if (row + 1 < a.doc.rows() && a.eol) drawMark(a, dc, L'\n', x, y, a.colors[selectedBreak ? SelectedInk : Marks]);
    if (row + 1 == a.doc.rows() && a.eof) ExtTextOutW(dc, x, y + a.textTop, ETO_CLIPPED, &clip, L"[EOF]", 5, nullptr);
}

int wordClass(wchar_t c) {
    if (iswspace(c)) return 0;
    if (iswalnum(c) || c == L'_' || c >= 0x3000) return 1;
    return 2;
}

Pos wordMove(View text, Pos at, bool backward) {
    if (backward) {
        while (at && !wordClass(text[previous(text, at)])) at = previous(text, at);
        if (!at) return 0;
        int kind = wordClass(text[previous(text, at)]);
        while (at && wordClass(text[previous(text, at)]) == kind) at = previous(text, at);
        return at;
    }
    if (at < text.size()) {
        int kind = wordClass(text[at]);
        while (at < text.size() && wordClass(text[at]) == kind) at = step(text, at);
        while (at < text.size() && !wordClass(text[at])) at = step(text, at);
    }
    return at;
}

std::wstring expandTabs(View line, unsigned tabs) {
    std::wstring out;
    out.reserve(line.size());
    Pos col = 0;
    for (Pos p = 0; p < line.size();) {
        const Pos next = step(line, p);
        const Pos width = cellWidth(line[p], col, tabs);
        if (line[p] == L'\t') out.append(width, L' ');
        else out.append(line.substr(p, next - p));
        col += width;
        p = next;
    }
    return out;
}


std::wstring extractBlock(View line, Pos left, Pos right, unsigned tabs) {
    std::wstring result;
    Pos col = 0, written = left;
    for (Pos p = 0; p < line.size() && col < right;) {
        const Pos next = step(line, p);
        const Pos after = col + cellWidth(line[p], col, tabs);
        if (col >= left && after <= right && line[p] != L'\t') {
            result.append(col - written, L' ');
            result.append(line.substr(p, next - p));
            written = after;
        }
        p = next;
        col = after;
    }
    result.append(right - written, L' ');
    return result;
}

std::vector<View> splitLines(View text) {
    std::vector<View> lines;
    for (size_t from = 0;;) {
        const size_t at = text.find_first_of(L"\r\n", from);
        if (at == View::npos) { lines.push_back(text.substr(from)); return lines; }
        lines.push_back(text.substr(from, at - from));
        from = at + (text[at] == L'\r' && at + 1 < text.size() && text[at + 1] == L'\n' ? 2 : 1);
    }
}

struct Clipboard {
    explicit Clipboard(HWND window) : opened(OpenClipboard(window) != 0) {}
    ~Clipboard() { if (opened) CloseClipboard(); }
    bool opened;
};

bool writeClipboard(HWND window, View text, UINT format) {
    Clipboard clipboard(window);
    if (!clipboard.opened) return false;
    HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    if (!handle) return false;
    auto* buffer = static_cast<wchar_t*>(GlobalLock(handle));
    if (!buffer) { GlobalFree(handle); return false; }
    std::copy(text.begin(), text.end(), buffer);
    buffer[text.size()] = 0;
    GlobalUnlock(handle);
    if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, handle)) { GlobalFree(handle); return false; }
    if (format) {
        HGLOBAL flag = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 1);
        if (flag && !SetClipboardData(format, flag)) GlobalFree(flag);
    }
    return true;
}

}

Point App::position(Pos p) const {
    const Pos row = doc.rowAt(p);
    return {row, columnOf(doc.line(row), std::min(p, doc.end(row)) - doc.start(row), tab)};
}

Pos App::offset(Point point) const {
    return doc.start(point.row) + offsetAt(doc.line(point.row), point.col, tab, true);
}

Point App::hit(POINT point) const {
    const Pos row = std::min<Pos>(displayRows() - 1, scrollY + std::max(0L, point.y - rulerHeight) / lineHeight);
    const Pos col = std::min<Pos>(maxColumn, scrollX + std::max(0L, point.x - origin() + cell / 2) / cell);
    return {row, col};
}

void App::updateWrap() {
    unsigned columns = 0;
    if (wrapMode == WrapMode::Columns) columns = wrapColumns;
    if (wrapMode == WrapMode::Window)
        columns = std::max(1, (int(area.right) - origin() - std::max(1, px(2))) / cell);
    const uint64_t version = doc.textVersion();
    if (wrapVersion == version && indexedWrapColumns == columns && indexedTab == tab && !mixedWrap) return;
    // Same text at a new width or tab size. While the frame is being dragged and a full rebuild is slow
    // enough to stutter, only the rows in view are wrapped at the new width. The index stays consistent
    // (rows out of view keep their older breaks) and is rebuilt in full once the drag ends.
    const bool reflow = wrapVersion == version;
    const bool partial = reflow && sizing && slowWrap && indexedTab == tab && columns;
    // The text at the top of the view stays there when the width changes.
    const Pos shown = reflow ? displayLine(std::min(scrollY, displayRows() - 1)).start : absent;
    const Pos top = !reflow ? absent : sizing && sizingTop <= doc.length() ? sizingTop : shown;
    trailingWrap = absent;
    if (indexedWrapColumns != columns || indexedTab != tab) desired = absent;
    LARGE_INTEGER began, ended, frequency;
    QueryPerformanceCounter(&began);
    bool full = true;
    try {
        LineEdit change = doc.lastLineEdit();
        if (partial) {
            const Pos row = doc.rowAt(std::min(shown, top));
            const Pos end = static_cast<Pos>(std::min<uint64_t>(doc.rows(), uint64_t(row) + pageRows() + 1));
            change = {row, doc.start(end), end, 0, 0};
        }
        const bool incremental = partial || (!mixedWrap && columns && indexedWrapColumns == columns && indexedTab == tab &&
            wrapVersion != UINT64_MAX && wrapVersion + 1 == version && change.newEndRow);
        full = !incremental;
        if (full) wrapBreaks.clear();
        auto indexAt = [&](Pos at) {
            return static_cast<size_t>(std::lower_bound(wrapBreaks.begin(), wrapBreaks.end(), at,
                [](const WrapBreak& entry, Pos value) { return entry.start < value; }) - wrapBreaks.begin());
        };
        const Pos first = incremental ? change.firstRow : 0;
        const Pos last = incremental ? change.newEndRow : doc.rows();
        const size_t begin = incremental ? indexAt(doc.start(first)) : 0;
        const size_t end = incremental ? indexAt(change.oldEndOffset) : 0;
        std::vector<WrapBreak> inserted;
        auto& breaks = incremental ? inserted : wrapBreaks;
        if (columns && uint64_t(doc.longestUnits()) * tab > columns) {
            for (Pos row = first; row < last; ++row) {
                const View line = doc.line(row);
                if (uint64_t(line.size()) * tab <= columns) continue;
                const Pos start = doc.start(row);
                Pos offset = 0;
                uint64_t column = 0;
                while (offset < line.size()) {
                    const Pos phase = static_cast<Pos>(column % tab);
                    Pos nextColumn;
                    const auto remaining = line.substr(offset);
                    Pos units = offsetAt(remaining, phase + columns, tab, false, &nextColumn, phase);
                    if (!units) {
                        units = step(remaining, 0);
                        nextColumn = phase + cellWidth(remaining.front(), phase, tab);
                    }
                    offset += units;
                    if (offset == line.size()) break;
                    column += nextColumn - phase;
                    const auto display = row + static_cast<Pos>(begin + breaks.size()) + 1;
                    breaks.push_back({start + offset, display, column});
                }
            }
        }
        if (incremental) {
            const int64_t shift = change.rowDelta + int64_t(inserted.size()) - int64_t(end - begin);
            if (shift || change.offsetDelta) {
                for (size_t i = end; i < wrapBreaks.size(); ++i) {
                    auto& entry = wrapBreaks[i];
                    entry.start = static_cast<Pos>(entry.start + change.offsetDelta);
                    entry.displayRow = static_cast<Pos>(entry.displayRow + shift);
                }
            }
            wrapBreaks.erase(wrapBreaks.begin() + begin, wrapBreaks.begin() + end);
            wrapBreaks.insert(wrapBreaks.begin() + begin, inserted.begin(), inserted.end());
        }
    } catch (...) {
        wrapBreaks.clear();
        wrapVersion = UINT64_MAX;
        mixedWrap = false;
        scrollY = 0;
        throw;
    }
    mixedWrap = partial;
    if (!partial) {
        wrapVersion = version;
        indexedWrapColumns = columns;
        indexedTab = tab;
    }
    if (top != absent) scrollY = displayPosition(top).row;
    if (full) {
        QueryPerformanceCounter(&ended);
        QueryPerformanceFrequency(&frequency);
        slowWrap = (ended.QuadPart - began.QuadPart) * 250 > frequency.QuadPart;  // over 4 ms
    }
}

DisplayLine App::displayLine(Pos row) const {
    const auto after = std::upper_bound(wrapBreaks.begin(), wrapBreaks.end(), row,
        [](Pos value, const WrapBreak& entry) { return value < entry.displayRow; });
    const Pos logical = row - static_cast<Pos>(after - wrapBreaks.begin());
    const bool continuation = after != wrapBreaks.begin() && (after - 1)->displayRow == row;
    const bool last = after == wrapBreaks.end() || after->displayRow != row + 1;
    return {logical, continuation ? (after - 1)->start : doc.start(logical),
        last ? doc.end(logical) : after->start, continuation ? (after - 1)->column : 0, last};
}

Point App::displayPosition(Pos at, bool trailing) const {
    const Pos logical = doc.rowAt(at);
    const auto next = std::lower_bound(wrapBreaks.begin(), wrapBreaks.end(), at,
        [](const WrapBreak& entry, Pos value) { return entry.start < value; });
    const bool beginning = next != wrapBreaks.end() && next->start == at && !trailing;
    const Pos row = logical + static_cast<Pos>(next - wrapBreaks.begin()) + beginning;
    const auto line = displayLine(row);
    const Pos phase = static_cast<Pos>(line.column % tab);
    const Pos units = std::min(at, line.end) - line.start;
    return {row, columnOf(doc.text().substr(line.start, units), units, tab, phase) - phase};
}

Point App::activeDisplayPosition() const {
    Point result = displayPosition(caret, caret == trailingWrap);
    if (!block.active) return result;
    const auto line = displayLine(result.row);
    result.col = block.caret.col > line.column ? static_cast<Pos>(block.caret.col - line.column) : 0;
    return result;
}

Pos App::displayOffset(Point point) const {
    const auto line = displayLine(point.row);
    const Pos phase = static_cast<Pos>(line.column % tab);
    return line.start + offsetAt(doc.text().substr(line.start, line.end - line.start), phase + point.col, tab, true, nullptr, phase);
}

Pos App::placeOnDisplay(Point point) {
    const auto at = displayOffset(point);
    const auto line = displayLine(point.row);
    trailingWrap = !line.last && at == line.end ? at : absent;
    return at;
}

void App::setFonts() {
    HDC dc = GetDC(main);
    if (!dc) return;
    for (auto* font : {&textFont, &lineNumberFont, &rulerFont}) {
        LOGFONTW spec = font->spec;
        spec.lfHeight = MulDiv(spec.lfHeight, dpi * zoom, 96 * normalZoom);
        HFONT next = CreateFontIndirectW(&spec);
        if (!next) continue;
        if (font->handle) DeleteObject(font->handle);
        font->handle = next;
        const auto old = SelectObject(dc, next);
        SIZE size;
        TEXTMETRICW metrics;
        if (GetTextExtentPoint32W(dc, L"0", 1, &size)) font->width = std::max(1L, size.cx);
        if (GetTextMetricsW(dc, &metrics)) font->height = metrics.tmHeight + metrics.tmExternalLeading;
        if (font == &rulerFont) {
            const View heading = language.text(L"RulerHeading", L"行");
            if (GetTextExtentPoint32W(dc, heading.data(), static_cast<int>(heading.size()), &size))
                rulerHeadingWidth = std::max(int(size.cx), 2 * font->width);
        }
        SelectObject(dc, old);
    }
    lostUnderscore = textFont.handle && !inked(dc, textFont.handle, L'_', textFont.width, textFont.height);
    lostOverline = textFont.handle && !inked(dc, textFont.handle, L'￣', 2 * textFont.width, textFont.height);
    ReleaseDC(main, dc);
    // Keywords a profile marks bold are drawn with this font at the text font's cell widths.
    LOGFONTW bold = textFont.spec;
    bold.lfHeight = MulDiv(bold.lfHeight, dpi * zoom, 96 * normalZoom);
    bold.lfWeight = FW_BOLD;
    if (HFONT next = CreateFontIndirectW(&bold)) {
        if (boldFont) DeleteObject(boldFont);
        boldFont = next;
    }
    cell = textFont.width;
    widest = 0;
}

void App::setZoom(int percent) {
    percent = std::clamp(percent, minZoom, maxZoom);
    if (zoom == percent) return;
    zoom = percent;
    setFonts();
    refresh(false);
}

void App::createCaret() {
    if (hasCaret) DestroyCaret();
    caretWidth = std::max(1, px(2));
    caretHeight = textLineHeight() - 2;
    hasCaret = CreateCaret(main, nullptr, caretWidth, caretHeight) != 0;
    caretShown = false;
}

void App::setTheme() {
    constexpr const wchar_t* keys[] = {L"Background", L"Text", L"CurrentLine", L"Selection", L"SelectedText", L"Margin", L"MarginText", L"Marks"};
    const Ini settings(ini);
    for (size_t i = 0; i < _countof(brushes); ++i) {
        colors[i] = palette[theme][i];
        parseColor(settings.text(L"CustomTheme", keys[i]), colors[i]);
        if (brushes[i]) DeleteObject(brushes[i]);
        brushes[i] = CreateSolidBrush(colors[i]);
    }
    setSyntaxColors();
    const BOOL dark = theme != 0;
    DwmSetWindowAttribute(main, 20, &dark, sizeof(dark));
    SetWindowTheme(main, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
    InvalidateRect(main, nullptr, FALSE);
}

void App::setSyntaxColors() {
    for (size_t i = 0; i < _countof(syntax); ++i) {
        syntax[i] = syntaxPalette[theme][i];
        parseColor(profile.colors[i], syntax[i]);
    }
}

void App::layout() {
    GetClientRect(main, &area);
    area.bottom = std::max(0L, area.bottom - statusHeight);
    inset = px(9);
    lineHeight = std::max(textLineHeight(), numbers ? lineNumberFont.height : 0);
    if (hasCaret && (caretHeight != textLineHeight() - 2 || caretWidth != std::max(1, px(2)))) createCaret();
    textTop = (lineHeight - textFont.height) / 2;
    rulerHeight = ruler ? std::max(px(12), rulerFont.height + px(2)) : px(2);
    Pos rows = doc.rows();
    int digits = 1;
    for (; rows >= 10; rows /= 10) ++digits;
    const int numberWidth = digits * lineNumberFont.width;
    gutter = numbers ? std::max(px(42), std::max(numberWidth, ruler ? rulerHeadingWidth : 0) + px(21)) : 0;
}

void App::resize() {
    if (status) {
        SendMessageW(status, WM_SIZE, 0, 0);
        RECT rect;
        GetWindowRect(status, &rect);
        statusHeight = rect.bottom - rect.top;
        RECT client;
        GetClientRect(main, &client);
        const LONG right = client.right;
        const LONG available = std::max(0L, right - px(338));
        const int parts[] = {available, std::min<LONG>(right, available + px(114)),
            std::min<LONG>(right, available + px(236)), std::min<LONG>(right, available + px(282)), -1};
        SendMessageW(status, SB_SETPARTS, _countof(parts), reinterpret_cast<LPARAM>(parts));
    }
    refresh(false);
}

void App::refreshTitle() {
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring name = path.empty() ? language.text(L"Untitled", L"無題") : path.substr(slash == std::wstring::npos ? 0 : slash + 1);
    std::wstring title = name;
    if (doc.dirty()) title += L" *";
    if (readOnly) title.append(L" [").append(language.text(L"ReadOnlyTitle", L"読み取り専用")).append(L"]");
    if (disk == Disk::Changed) title.append(L" [").append(language.text(L"ChangedTitle", L"外部で変更")).append(L"]");
    if (disk == Disk::Missing) title.append(L" [").append(language.text(L"MissingTitle", L"削除済み")).append(L"]");
    title += L" — TPadLike";
    wchar_t existing[512];
    GetWindowTextW(main, existing, _countof(existing));
    if (title != existing) SetWindowTextW(main, title.c_str());
}

void App::refresh(bool visible) {
    if (!main) return;
    layout();
    updateWrap();
    const Point active = activeDisplayPosition();
    const Pos rows = pageRows(), cols = pageCols(), total = displayRows();
    const bool windowWrap = wrapMode == WrapMode::Window;
    if (windowWrap) scrollX = 0;
    if (visible) {
        if (active.row < scrollY) scrollY = active.row;
        if (active.row - scrollY >= rows) scrollY = active.row - rows + 1;
        if (!windowWrap) {
            if (active.col < scrollX) scrollX = active.col;
            if (active.col - scrollX >= cols) scrollX = active.col - cols + 1;
        }
    }
    scrollY = std::min(scrollY, total > rows ? total - rows : 0);
    Pos span = std::max(indexedWrapColumns, active.col);
    if (wrapMode == WrapMode::Off) {
        span = std::max({doc.longestUnits(), widest, active.col, scrollX, block.active ? block.right() : 0u});
        const Pos end = std::min(doc.rows(), scrollY + rows + 1);
        for (Pos row = scrollY; row < end; ++row) {
            const auto line = doc.line(row);
            constexpr Pos sampled = 8192;
            const Pos units = static_cast<Pos>(line.size());
            if (units <= sampled) span = std::max(span, columnOf(line, units, tab));
            else span = std::max(span, static_cast<Pos>(std::min<uint64_t>(INT32_MAX - 16, uint64_t(units) * 2)));
        }
        widest = span;
    }
    const Pos maxCol = windowWrap ? cols - 1 : std::min<Pos>(INT32_MAX - 1, span + 6);
    SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL, 0,
        static_cast<int>(total - 1), rows, static_cast<int>(scrollY), 0};
    SetScrollInfo(main, SB_VERT, &info, TRUE);
    info.nMax = static_cast<int>(maxCol);
    info.nPage = cols;
    scrollX = std::min<Pos>(scrollX, maxCol + 1 > cols ? maxCol + 1 - cols : 0);
    info.nPos = static_cast<int>(scrollX);
    SetScrollInfo(main, SB_HORZ, &info, TRUE);
    if (status) {
        std::wstring detail;
        if (statusNote.empty()) {
            if (block.active) detail.append(language.text(L"BlockSelection", L"矩形選択")).append(L"  ");
            detail += language.format(L"RowCount", L"{1} 行", {std::to_wstring(doc.rows())});
        } else {
            detail = statusNote;
        }
        const auto line = displayLine(active.row);
        const uint64_t logicalCol = block.active ? block.caret.col : line.column + active.col;
        const auto location = language.format(L"CaretPosition", L"{1} 行  {2} 桁",
            {std::to_wstring(line.row + 1), std::to_wstring(logicalCol + 1)});
        const auto* encoding = doc.encoding == Encoding::Auto ? language.text(L"AutoEncoding", encodingNames[0]) :
            encodingNames[static_cast<int>(doc.encoding)];
        const auto zoomLabel = std::to_wstring(zoom) + L'%';
        const wchar_t* labels[]{detail.c_str(), location.c_str(), encoding, newlineNames[static_cast<int>(doc.newline)], zoomLabel.c_str()};
        for (size_t i = 0; i < _countof(labels); ++i) SendMessageW(status, SB_SETTEXTW, i, reinterpret_cast<LPARAM>(labels[i]));
    }
    syncCaret();
    InvalidateRect(main, &area, FALSE);
}

void App::syncCaret() {
    if (!hasCaret) return;
    const Point active = activeDisplayPosition();
    const int x = grid(*this, active.col);
    const int64_t y = rulerHeight + (int64_t(active.row) - scrollY) * lineHeight;
    const bool on = x >= origin() && x < area.right && y >= rulerHeight && y < area.bottom;
    if (on) SetCaretPos(x, static_cast<int>(y) + (lineHeight - caretHeight) / 2);
    if (on != caretShown) {
        if (on) ShowCaret(main); else HideCaret(main);
        caretShown = on;
    }
    if (on) {
        HIMC im = ImmGetContext(main);
        if (im) {
            COMPOSITIONFORM where{};
            where.dwStyle = CFS_POINT;
            where.ptCurrentPos = {x, static_cast<LONG>(y)};
            ImmSetCompositionWindow(im, &where);
            CANDIDATEFORM candidate{};
            candidate.dwStyle = CFS_EXCLUDE;
            candidate.ptCurrentPos = {x, static_cast<LONG>(y) + lineHeight};
            candidate.rcArea = {x, static_cast<LONG>(y), x + cell, static_cast<LONG>(y) + lineHeight};
            ImmSetCandidateWindow(im, &candidate);
            ImmReleaseContext(main, im);
        }
    }
}

void App::paint() {
    PAINTSTRUCT state;
    HDC window = BeginPaint(main, &state);
    if (area.right <= 0 || area.bottom <= 0) { EndPaint(main, &state); return; }
    if (!backDC) backDC = CreateCompatibleDC(window);
    // Sized in 256 pixel steps so that dragging the frame does not allocate a bitmap for every pixel.
    const int width = (area.right + 255) & ~255, height = (area.bottom + 255) & ~255;
    if (backDC && (backingWidth != width || backingHeight != height)) {
        HBITMAP fresh = CreateCompatibleBitmap(window, width, height);
        if (fresh) {
            HGDIOBJ old = SelectObject(backDC, fresh);
            if (backing) DeleteObject(backing); else backOriginal = old;
            backing = fresh;
            backingWidth = width;
            backingHeight = height;
        }
    }
    const bool buffered = backing && backingWidth >= area.right && backingHeight >= area.bottom;
    HDC dc = buffered ? backDC : window;
    SetBkMode(dc, TRANSPARENT);
    FillRect(dc, &area, brushes[Paper]);
    const Point active = activeDisplayPosition();
    const bool fixedRuler = ruler && wrapMode == WrapMode::Columns;
    const int rulerRight = fixedRuler ? std::min<int>(area.right, std::max(origin(), grid(*this, wrapColumns) + 1)) : area.right;
    fill(dc, 0, 0, rulerRight, rulerHeight, brushes[Margin]);
    fill(dc, 0, rulerHeight, gutter, area.bottom, brushes[Margin]);
    if (gutter) fill(dc, gutter - 1, 0, gutter, area.bottom, brushes[Marks]);
    fill(dc, 0, rulerHeight - 1, rulerRight, rulerHeight, brushes[Marks]);
    if (ruler) {
        const auto oldFont = SelectObject(dc, rulerFont.handle);
        const auto oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
        HBRUSH brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        const Pos visibleEdge = scrollX + pageCols() + 1;
        const Pos edge = fixedRuler ? std::min(visibleEdge, wrapColumns) : visibleEdge;
        const RECT rulerArea{origin(), 0, rulerRight, rulerHeight - 1};
        // Tens are full height with the label beside them, fives two thirds and the rest one third.
        const int full = rulerHeight - 1;
        const int labelY = (full - rulerFont.height) / 2;
        auto drawScale = [&](COLORREF ink, COLORREF back, bool ticks) {
            SetDCBrushColor(dc, ink);
            SetTextColor(dc, ink);
            for (Pos col = scrollX; ticks && col <= edge; ++col) {
                const int x = grid(*this, col);
                const int length = col % 10 == 0 ? full : col % 5 == 0 ? full * 2 / 3 : full / 3;
                if (x < rulerRight) fill(dc, x, full - length, x + 1, full, brush);
            }
            SetDCBrushColor(dc, back);
            int nextLabelX = rulerArea.left;
            for (Pos col = (scrollX + 9) / 10 * 10; col <= edge; col += 10) {
                const int x = grid(*this, col);
                wchar_t label[16];
                const int n = decimal(label, col);
                SIZE size{};
                GetTextExtentPoint32W(dc, label, n, &size);
                int labelX = x + px(2);
                if (fixedRuler && col == wrapColumns && x < area.right) labelX = x - size.cx - px(2);
                if (labelX < nextLabelX || labelX >= rulerRight) continue;
                // Short ticks under the label are hidden so that its digits stay readable.
                fill(dc, labelX, 0, std::min<int>(labelX + size.cx, rulerRight), full, brush);
                ExtTextOutW(dc, labelX, labelY, ETO_CLIPPED, &rulerArea, label, n, nullptr);
                nextLabelX = labelX + size.cx + px(2);
            }
        };
        drawScale(colors[MarginInk], colors[Margin], true);
        // The caret's cell is drawn inverted.
        const int marker = grid(*this, active.col);
        if (marker >= origin() && marker < rulerRight) {
            const int markerRight = std::min(marker + cell, rulerRight);
            SetDCBrushColor(dc, accent[theme]);
            fill(dc, marker, 0, markerRight, full, brush);
            const int saved = SaveDC(dc);
            IntersectClipRect(dc, marker, 0, markerRight, full);
            drawScale(colors[Paper], accent[theme], false);
            RestoreDC(dc, saved);
        }
        if (gutter) {
            SetTextColor(dc, accent[theme]);
            const RECT headingArea{0, 0, gutter - 1, rulerHeight};
            const View heading = language.text(L"RulerHeading", L"行");
            ExtTextOutW(dc, px(11), labelY, ETO_CLIPPED, &headingArea, heading.data(), static_cast<UINT>(heading.size()), nullptr);
        }
        SelectObject(dc, oldBrush);
        if (oldFont) SelectObject(dc, oldFont);
    }
    const auto oldFont = SelectObject(dc, textFont.handle);
    Pos endRow = scrollY;
    const Pos caretRow = doc.rowAt(caret);
    // A row is classified once from its start, so that a wrapped row is coloured as one line.
    static std::vector<Kind> kinds;
    const bool colored = profile.colored();
    Pos kindRow = absent;
    SyntaxState rowState = syntaxCode;
    for (int y = rulerHeight; endRow < displayRows() && y < area.bottom; ++endRow, y += lineHeight) {
        const auto line = displayLine(endRow);
        if (colored && line.row != kindRow) {
            if (kindRow == absent) rowState = entryState(*this, line.row);
            rowState = classify(profile, doc.line(line.row).substr(0, syntaxLimit), rowState, &kinds);
            kindRow = line.row;
        }
        drawLine(*this, dc, line, caretRow, y, colored ? &kinds : nullptr);
    }
    if (numbers) {
        const auto previousFont = SelectObject(dc, lineNumberFont.handle);
        const int numberTop = (lineHeight - lineNumberFont.height) / 2;
        int y = rulerHeight;
        for (Pos row = scrollY; row < endRow; ++row, y += lineHeight) {
            const auto line = displayLine(row);
            if (line.column) continue;
            const bool here = caretRow == line.row;
            wchar_t label[16];
            const int n = decimal(label, line.row + 1);
            SetTextColor(dc, here ? accent[theme] : colors[MarginInk]);
            TextOutW(dc, gutter - px(10) - n * lineNumberFont.width, y + numberTop, label, n);
            if (here) {
                HBRUSH brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
                SetDCBrushColor(dc, accent[theme]);
                fill(dc, px(3), y + px(4), px(5), y + lineHeight - px(4), brush);
            }
        }
        if (previousFont) SelectObject(dc, previousFont);
    }
    if (composing && !composition.empty() && active.row >= scrollY && active.row < scrollY + pageRows() + 1 && active.col >= scrollX) {
        const int x = grid(*this, active.col);
        const int y = rulerHeight + static_cast<int>(active.row - scrollY) * lineHeight;
        const Pos end = active.col + columnOf(composition, static_cast<Pos>(composition.size()), tab);
        const int right = std::min<int>(area.right, grid(*this, end));
        fill(dc, x, y, right, y + lineHeight, brushes[Current]);
        RECT clip{x, y, right, y + lineHeight};
        SetTextColor(dc, colors[Ink]);
        fallbackGlyph(dc, x, y + textTop, composition, clip);
        SetDCBrushColor(dc, accent[theme]);
        fill(dc, x, y + lineHeight - 2, right, y + lineHeight - 1, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    if (oldFont) SelectObject(dc, oldFont);
    if (buffered) {
        const RECT& r = state.rcPaint;
        BitBlt(window, r.left, r.top, r.right - r.left, r.bottom - r.top, dc, r.left, r.top, SRCCOPY);
    }
    EndPaint(main, &state);
}

void App::destroyGraphics() {
    if (backOriginal) SelectObject(backDC, backOriginal);
    if (backing) DeleteObject(backing);
    if (backDC) DeleteDC(backDC);
    for (const auto* font : {&textFont, &lineNumberFont, &rulerFont}) {
        if (font->handle) DeleteObject(font->handle);
    }
    if (boldFont) DeleteObject(boldFont);
    for (HBRUSH brush : brushes) if (brush) DeleteObject(brush);
}

void App::scroll(bool horizontal, int command, int count) {
    const int bar = horizontal ? SB_HORZ : SB_VERT;
    SCROLLINFO info{sizeof(info), SIF_ALL};
    if (!GetScrollInfo(main, bar, &info)) return;
    int64_t value = info.nPos;
    switch (command) {
    case SB_LINEUP: value -= count; break;
    case SB_LINEDOWN: value += count; break;
    case SB_PAGEUP: value -= std::max(1u, info.nPage); break;
    case SB_PAGEDOWN: value += std::max(1u, info.nPage); break;
    case SB_TOP: value = 0; break;
    case SB_BOTTOM: value = info.nMax; break;
    case SB_THUMBPOSITION: case SB_THUMBTRACK: value = info.nTrackPos; break;
    default: return;
    }
    auto& position = horizontal ? scrollX : scrollY;
    position = static_cast<Pos>(std::clamp<int64_t>(value, 0,
        std::max<int64_t>(0, int64_t(info.nMax) + 1 - info.nPage)));
    refresh(false);
}

void App::resetView() {
    caret = anchor = scrollX = scrollY = widest = 0;
    desired = trailingWrap = absent;
    block = {};
    statusNote.clear();
    refreshTitle();
    refresh();
}

void App::updateIme(LPARAM flags) {
    HIMC im = ImmGetContext(main);
    if (!im) return;
    auto read = [&](DWORD kind) {
        const LONG bytes = ImmGetCompositionStringW(im, kind, nullptr, 0);
        std::wstring value(bytes > 0 ? bytes / sizeof(wchar_t) : 0, L'\0');
        if (!value.empty()) ImmGetCompositionStringW(im, kind, value.data(), bytes);
        return value;
    };
    std::wstring result;
    try {
        if (flags & GCS_RESULTSTR) result = read(GCS_RESULTSTR);
        if (flags & GCS_COMPSTR) composition = read(GCS_COMPSTR); else composition.clear();
    } catch (...) { ImmReleaseContext(main, im); throw; }
    ImmReleaseContext(main, im);
    if (!result.empty()) type(result);
    else refresh();
}

std::wstring App::editNote(uint64_t version, Pos repaired) const {
    std::wstring message;
    if (repaired)
        message = language.format(L"SurrogatesRepaired", L"対になっていないサロゲート {1} 個を U+FFFD に置き換えました。",
            {std::to_wstring(repaired)});
    if (doc.version() != version && !doc.canUndo()) {
        if (!message.empty()) message += L' ';
        message += language.text(L"UndoHistoryDiscarded", L"編集が大きいため元に戻す履歴を破棄しました。");
    }
    return message;
}

void App::replaceRange(Pos at, Pos count, std::wstring text, bool highlight) {
    if (text.size() > maxText || int64_t(doc.length()) - count + text.size() > maxText) throw std::length_error("document size");
    const Pos repaired = makeWellFormed(text);
    const uint64_t version = doc.version();
    const Pos after = at + static_cast<Pos>(text.size());
    std::vector<Edit> edits;
    edits.push_back({at, count, std::move(text)});
    doc.edit(std::move(edits), caret, after);
    caret = after;
    anchor = highlight ? at : after;
    desired = trailingWrap = absent;
    block = {};
    statusNote = editNote(version, repaired);
    refreshTitle();
    refresh();
}

bool App::mutableText() {
    if (!readOnly) return true;
    MessageBeep(MB_ICONWARNING);
    return false;
}

void App::insert(std::wstring text) {
    if (!mutableText()) return;
    if (block.active) { editBlock(text); return; }
    replaceRange(lo(), hi() - lo(), std::move(text));
}

void App::type(View text) {
    if (text.empty()) return;
    insert(normalize(text, doc.newline));
}

void App::remove(bool before, bool word) {
    if (!mutableText()) return;
    if (block.active) { editBlock({}, true, before); return; }
    if (selected()) { replaceRange(lo(), hi() - lo(), {}); return; }
    const Pos other = word ? wordMove(doc.text(), caret, before) : before ? previous(doc.text(), caret) : step(doc.text(), caret);
    if (other != caret) replaceRange(std::min(other, caret), std::max(other, caret) - std::min(other, caret), {});
}

void App::key(UINT key) {
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    const bool alt = GetKeyState(VK_MENU) < 0;
    if (key == VK_ESCAPE && (block.active || selected())) {
        block = {}; anchor = caret; refresh(); return;
    }
    if (key == VK_BACK || key == VK_DELETE) { remove(key == VK_BACK, ctrl); return; }
    if (key == VK_RETURN) {
        if (block.active) {
            if (!mutableText()) return;
            block = {}; anchor = caret;
        }
        std::wstring indent(doc.eol());
        if (autoIndent) {
            const Pos row = doc.rowAt(lo());
            const View line = doc.line(row);
            Pos prefix = 0;
            const Pos limit = std::min<Pos>(static_cast<Pos>(line.size()), lo() - doc.start(row));
            while (prefix < limit && (line[prefix] == L' ' || line[prefix] == L'\t')) ++prefix;
            indent.append(line.substr(0, prefix));
        }
        insert(std::move(indent)); return;
    }
    if (key == VK_TAB) {
        if (shift || (selected() && doc.rowAt(lo()) != doc.rowAt(hi()) && !block.active)) transform(shift ? Unindent : Indent);
        else type(L"\t");
        return;
    }
    const bool horizontal = key == VK_LEFT || key == VK_RIGHT;
    const bool arrow = horizontal || key == VK_UP || key == VK_DOWN;
    if ((shift && alt && arrow) || (block.active && shift && arrow)) {
        if (!block.active) { const Point here = position(caret); block = {true, here, here}; }
        auto& point = block.caret;
        if (key == VK_LEFT && point.col) --point.col;
        if (key == VK_RIGHT && point.col < maxColumn) ++point.col;
        if (key == VK_UP && point.row) --point.row;
        if (key == VK_DOWN && point.row + 1 < doc.rows()) ++point.row;
        caret = anchor = offset(point);
        trailingWrap = absent;
        refresh(); return;
    }
    if (ctrl && !shift && (key == VK_UP || key == VK_DOWN)) {
        scroll(false, key == VK_UP ? SB_LINEUP : SB_LINEDOWN); return;
    }
    if (!arrow && key != VK_HOME && key != VK_END && key != VK_PRIOR && key != VK_NEXT) return;
    if (block.active) { block = {}; anchor = caret; }
    const Point point = displayPosition(caret, caret == trailingWrap);
    if (horizontal) {
        trailingWrap = absent;
        const bool left = key == VK_LEFT;
        if (selected() && !shift && !ctrl) caret = left ? lo() : hi();
        else caret = ctrl ? wordMove(doc.text(), caret, left) : left ? previous(doc.text(), caret) : step(doc.text(), caret);
        desired = absent;
    } else if (key == VK_HOME || key == VK_END) {
        if (ctrl) {
            caret = key == VK_HOME ? 0 : doc.length();
            trailingWrap = absent;
        } else caret = placeOnDisplay({point.row, key == VK_HOME ? 0u : maxColumn});
        desired = absent;
    } else {
        if (desired == absent) desired = point.col;
        const int count = key == VK_PRIOR || key == VK_NEXT ? std::max(1, pageRows() / (ctrl ? 2 : 1) - 1) : 1;
        const int delta = key == VK_UP || key == VK_PRIOR ? -count : count;
        const Pos row = static_cast<Pos>(std::clamp<int64_t>(int64_t(point.row) + delta, 0, displayRows() - 1));
        if (key == VK_PRIOR || key == VK_NEXT) scrollY = static_cast<Pos>(std::max<int64_t>(0, int64_t(scrollY) + delta));
        caret = placeOnDisplay({row, desired});
    }
    if (!shift) anchor = caret;
    refresh();
}

void App::drag(POINT point, bool initial) {
    if (!initial) {
        if (point.y < rulerHeight) scroll(false, SB_LINEUP);
        if (point.y >= area.bottom) scroll(false, SB_LINEDOWN);
        if (point.x < origin() && !draggingLines) scroll(true, SB_LINEUP, 2);
        if (point.x >= area.right) scroll(true, SB_LINEDOWN, 2);
    }
    const Point display = hit(point);
    const auto line = displayLine(display.row);
    const Pos at = placeOnDisplay(display);
    const Pos col = line.last ? display.col : std::min(display.col, displayPosition(line.end, true).col);
    const Point here{line.row, static_cast<Pos>(std::min<uint64_t>(maxColumn, line.column + col))};
    if (initial) {
        const bool shift = GetKeyState(VK_SHIFT) < 0;
        const bool rect = GetKeyState(VK_MENU) < 0 || block.active;
        draggingLines = point.x < gutter && !rect;
        if (rect) {
            const Point from = shift && block.active ? block.anchor : shift ? position(anchor) : here;
            block = {true, from, here};
            anchor = at;
        } else {
            block = {};
            if (!shift) anchor = draggingLines ? doc.start(here.row) : at;
        }
    }
    if (block.active) { block.caret = here; caret = at; }
    else if (draggingLines) {
        if (here.row >= doc.rowAt(anchor)) caret = doc.start(here.row + 1);
        else caret = doc.start(here.row);
    } else caret = at;
    desired = absent;
    refresh(false);
}

void App::selectWord(Pos at) {
    const Pos row = doc.rowAt(at), start = doc.start(row), end = doc.end(row);
    const View text = doc.text();
    block = {};
    trailingWrap = absent;
    if (at == end && at > start) at = previous(text, at);
    const int kind = at < end ? wordClass(text[at]) : -1;
    anchor = caret = at;
    while (anchor > start && wordClass(text[previous(text, anchor)]) == kind) anchor = previous(text, anchor);
    while (caret < end && wordClass(text[caret]) == kind) caret = step(text, caret);
    refresh();
}

void App::copy(bool cut, bool wholeLine) {
    if (cut && !mutableText()) return;
    if (block.active && !wholeLine) {
        if (block.left() == block.right()) return;
        std::wstring contents;
        for (Pos row = block.top(); row <= block.bottom(); ++row) {
            if (row != block.top()) contents += L"\r\n";
            contents += extractBlock(doc.line(row), block.left(), block.right(), tab);
        }
        if (writeClipboard(main, contents, blockClipboard) && cut) editBlock({}, true);
        return;
    }
    const Pos row = doc.rowAt(caret);
    const Pos at = wholeLine ? doc.start(row) : lo();
    const Pos end = wholeLine ? doc.start(row + 1) : hi();
    if (at == end) return;
    if (writeClipboard(main, normalize(doc.text().substr(at, end - at), Newline::CrLf), 0) && cut) {
        if (wholeLine && row + 1 == doc.rows() && row && at == doc.start(row))
            replaceRange(doc.end(row - 1), end - doc.end(row - 1), {});
        else replaceRange(at, end - at, {});
    }
}

void App::paste(bool rectangle) {
    if (!mutableText()) return;
    std::wstring text;
    {
        Clipboard clipboard(main);
        if (!clipboard.opened) return;
        const HGLOBAL handle = GetClipboardData(CF_UNICODETEXT);
        if (!handle) return;
        const auto* data = static_cast<const wchar_t*>(GlobalLock(handle));
        if (!data) return;
        try { text.assign(data, wcsnlen(data, GlobalSize(handle) / sizeof(wchar_t))); }
        catch (...) { GlobalUnlock(handle); throw; }
        GlobalUnlock(handle);
        rectangle = rectangle || block.active || IsClipboardFormatAvailable(blockClipboard);
    }
    if (rectangle) editBlock(text);
    else insert(normalize(text, doc.newline));
}

void App::editBlock(View input, bool deleting, bool backspace) {
    if (!mutableText()) return;
    std::wstring text(input);
    const Pos repaired = makeWellFormed(text);
    const uint64_t version = doc.version();
    const Point here = position(caret);
    const Block range = block.active ? block : Block{true, here, here};
    const auto lines = splitLines(text);
    const Pos left = range.left(), right = range.right(), top = range.top();
    const Pos height = std::max(range.bottom() - top + 1, static_cast<Pos>(lines.size()));
    std::vector<Edit> edits;
    Pos finalCaret = doc.start(top);
    Pos nextColumn = deleting && backspace && left == right && left ? left - 1 : left;
    std::wstring extra;
    for (Pos i = 0; i < height; ++i) {
        const Pos row = top + i;
        const View addition = lines.size() == 1 ? lines.front() : i < lines.size() ? lines[i] : View{};
        if (row >= doc.rows()) {
            extra.append(doc.eol());
            if (!addition.empty()) { extra.append(left, L' '); extra.append(addition); }
            continue;
        }
        const View original = doc.line(row);
        std::wstring line = expandTabs(original, tab);
        Pos begin = offsetAt(line, left, tab, false);
        Pos end = offsetAt(line, right, tab, false);
        Pos col = columnOf(line, begin, tab);
        if (deleting && left == right) {
            if (col < left && begin == line.size()) continue;
            if (backspace) { if (!begin) continue; end = begin; begin = previous(line, begin); }
            else { end = step(line, begin); if (end == begin) continue; }
        } else {
            if (col < left && begin < line.size()) {
                col += cellWidth(line[begin], col, tab);
                begin = step(line, begin);
            }
            end = std::max(begin, end);
            if (!deleting && !addition.empty() && col < left) {
                line.append(left - col, L' ');
                begin = end = static_cast<Pos>(line.size());
            }
        }
        if (begin == end && addition.empty()) continue;
        if (!deleting) {
            Pos endColumn = columnOf(line, begin, tab);
            for (Pos p = 0; p < addition.size(); p = step(addition, p)) endColumn += cellWidth(addition[p], endColumn, tab);
            nextColumn = std::max(nextColumn, endColumn);
        }
        line.replace(begin, end - begin, addition);
        if (!i) finalCaret += begin + static_cast<Pos>(addition.size());
        edits.push_back({doc.start(row), static_cast<Pos>(original.size()), std::move(line)});
    }
    if (!extra.empty()) {
        if (!edits.empty() && edits.back().at + edits.back().count == doc.length()) edits.back().insert += extra;
        else edits.push_back({doc.length(), 0, std::move(extra)});
    }
    if (edits.empty()) return;
    doc.edit(std::move(edits), caret, finalCaret);
    if (range.top() != range.bottom() && lines.size() == 1) {
        block = {true, {range.top(), nextColumn}, {range.bottom(), nextColumn}};
        caret = anchor = offset(block.caret);
    } else {
        block = {};
        caret = anchor = std::min(doc.length(), finalCaret);
    }
    statusNote = editNote(version, repaired);
    refreshTitle();
    refresh();
}

void App::transform(UINT command) {
    if (!mutableText()) return;
    if (command == Upper || command == Lower || command == FullWidth || command == HalfWidth) {
        const Pos row = doc.rowAt(caret);
        const Pos at = selected() ? lo() : doc.start(row);
        const Pos end = selected() ? hi() : doc.end(row);
        if (at == end) return;
        const DWORD flags = command == Upper ? LCMAP_UPPERCASE : command == Lower ? LCMAP_LOWERCASE :
            command == FullWidth ? LCMAP_FULLWIDTH : LCMAP_HALFWIDTH;
        const wchar_t* locale = command == FullWidth || command == HalfWidth ? L"ja-JP" : LOCALE_NAME_USER_DEFAULT;
        const View from = doc.text().substr(at, end - at);
        const int count = LCMapStringEx(locale, flags, from.data(), static_cast<int>(from.size()), nullptr, 0, nullptr, nullptr, 0);
        if (!count) { alert(language.text(L"ConversionFailed", L"文字を変換できませんでした。")); return; }
        std::wstring result(count, L'\0');
        if (!LCMapStringEx(locale, flags, from.data(), static_cast<int>(from.size()), result.data(), count, nullptr, nullptr, 0)) {
            alert(language.text(L"ConversionFailed", L"文字を変換できませんでした。")); return;
        }
        replaceRange(at, end - at, std::move(result), selected());
        return;
    }
    const Pos first = block.active ? block.top() : doc.rowAt(lo());
    Pos last = block.active ? block.bottom() : doc.rowAt(hi());
    if (!block.active && selected() && last > first && hi() == doc.start(last)) --last;
    const bool highlight = selected() || block.active;
    std::vector<Edit> edits;
    int64_t delta = 0;
    for (Pos row = first; row <= last; ++row) {
        const View line = doc.line(row);
        const Pos start = doc.start(row);
        if (command == Indent || command == SpaceIndent) {
            std::wstring indentation = command == Indent ? L"\t" : std::wstring(tab, L' ');
            delta += indentation.size();
            edits.push_back({start, 0, std::move(indentation)});
        } else {
            const Pos length = static_cast<Pos>(line.size());
            Pos end = 0;
            if (command == Unindent) end = length && line[0] == L'\t';
            else while (end < length && end < tab && line[end] == L' ') ++end;
            if (end) { edits.push_back({start, end, {}}); delta -= end; }
        }
    }
    if (edits.empty()) return;
    const Pos begin = doc.start(first);
    const int64_t end = doc.end(last) + delta;
    const Pos after = static_cast<Pos>(std::clamp<int64_t>(highlight ? end : int64_t(caret) + delta, begin, end));
    const uint64_t version = doc.version();
    doc.edit(std::move(edits), caret, after);
    block = {};
    caret = after;
    // An indentation change must never leave the caret between surrogate units.
    if (caret && caret < doc.length() && high(doc.text()[caret - 1]) && low(doc.text()[caret])) ++caret;
    anchor = highlight ? begin : caret;
    statusNote = editNote(version, 0);
    refreshTitle();
    refresh();
}

void App::jump(Pos row) {
    caret = anchor = doc.start(std::min(row, doc.rows() - 1));
    block = {};
    desired = trailingWrap = absent;
    refresh();
}

void App::matchBracket() {
    constexpr View opens = L"([{<「（";
    constexpr View closing = L")]}>」）";
    const View text = doc.text();
    Pos p = caret;
    auto bracket = [&](Pos at) { return at < text.size() && (opens.find(text[at]) != View::npos || closing.find(text[at]) != View::npos); };
    if (!bracket(p) && p) p = previous(text, p);
    if (!bracket(p)) { note(language.text(L"NoBracket", L"カーソルの位置に括弧がありません。")); return; }
    size_t index = opens.find(text[p]);
    const bool forward = index != View::npos;
    if (!forward) index = closing.find(text[p]);
    const wchar_t from = text[p], to = forward ? closing[index] : opens[index];
    Pos depth = 1;
    while (forward ? p + 1 < text.size() : p > 0) {
        if (forward) ++p; else --p;
        if (text[p] == from) ++depth;
        if (text[p] == to && !--depth) {
            caret = anchor = p;
            block = {};
            desired = trailingWrap = absent;
            refresh();
            return;
        }
    }
    note(language.text(L"NoMatchingBracket", L"対応する括弧が見つかりません。"));
}

void App::find(bool reverse, bool replaceOne, bool replaceAll) {
    if ((replaceOne || replaceAll) && !mutableText()) return;
    Finder finder(searchEscapes ? unescape(query, doc.newline) : query, matchCase);
    auto message = [&](const wchar_t* text) {
        if (search) SetDlgItemTextW(search, IDC_MATCHES, text);
        note(text);
    };
    if (!finder.size()) { message(language.text(L"NoSearchTerm", L"検索文字列を入力してください。")); return; }
    if (replaceAll) {
        std::wstring with = searchEscapes ? unescape(replacement, doc.newline) : replacement;
        const Pos repaired = makeWellFormed(with);
        const uint64_t version = doc.version();
        const Pos count = doc.replaceAll(finder, with, caret);
        if (!count) { message(language.text(L"NoMatch", L"一致する文字列が見つかりません。")); return; }
        resetView();
        auto summary = language.format(L"ReplacementsMade", L"{1} 件を置換しました。", {std::to_wstring(count)});
        const auto notice = editNote(version, repaired);
        if (!notice.empty()) summary.append(L" ").append(notice);
        message(summary.c_str());
        return;
    }
    std::wstring notice;
    Pos from = reverse ? lo() : hi();
    if (replaceOne && selected() && !block.active && finder.matches(doc.text().substr(lo(), hi() - lo()))) {
        replaceRange(lo(), hi() - lo(), searchEscapes ? unescape(replacement, doc.newline) : replacement);
        if (!reverse) from = hi();
        notice = statusNote;
    }
    const View source = doc.text();
    Pos hit = reverse ? finder.prior(source, from) : finder.next(source, from);
    if (hit == absent) hit = reverse ? finder.prior(source, doc.length()) : finder.next(source, 0);
    if (hit == absent) {
        std::wstring summary = language.text(L"NoMatch", L"一致する文字列が見つかりません。");
        if (!notice.empty()) summary.append(L" ").append(notice);
        message(summary.c_str());
        return;
    }
    anchor = hit;
    caret = hit + finder.size();
    block = {};
    desired = trailingWrap = absent;
    message(notice.c_str());
}
