#pragma once

#include <windows.h>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pad {

using Pos = uint32_t;
using View = std::wstring_view;
constexpr Pos maxText = INT32_MAX - 2;
constexpr Pos maxColumn = INT32_MAX - 16;
constexpr Pos absent = UINT32_MAX;

enum class Encoding { Auto, Utf8, Bom, Cp932, Utf16Le };
enum class Newline { CrLf, Lf, Cr };
constexpr View newlines[] = { L"\r\n", L"\n", L"\r" };
constexpr const wchar_t* encodingNames[] = { L"自動判別", L"UTF-8N", L"UTF-8 BOM", L"Shift_JIS (CP932)", L"UTF-16 LE" };
constexpr const wchar_t* newlineNames[] = { L"CRLF", L"LF", L"CR" };

bool high(wchar_t c);
bool low(wchar_t c);
Pos step(View text, Pos at);
Pos previous(View text, Pos at);
Pos cellWidth(wchar_t c, Pos column, unsigned tabs);
Pos columnOf(View text, Pos units, unsigned tabs, Pos initial = 0);
Pos offsetAt(View text, Pos column, unsigned tabs, bool nearest, Pos* visual = nullptr, Pos initial = 0);
std::wstring normalize(View text, Newline newline);
std::wstring unescape(View text, Newline newline);
bool wellFormed(View text);
// Replaces each unpaired surrogate with U+FFFD in place and returns how many were replaced.
Pos makeWellFormed(std::wstring& text);

// Why load or save failed. Utf16 is a UTF-16 file that cannot be read as requested: big endian, a BOM that
// contradicts the requested encoding, or a missing BOM when UTF-16 LE was requested. code is a Win32 error (Open/Write), offset the first UTF-16 unit that the
// encoding cannot represent (Unmappable), kept the recovery file left behind by an interrupted overwrite.
enum class Reason { None, Open, TooLarge, Invalid, Utf16, Unmappable, Write };
struct Failure {
    Reason reason = Reason::None;
    DWORD code = 0;
    Pos offset = absent;
    std::wstring kept;
};

// A file's last write time and size, to tell whether it changed since the document read or wrote it.
struct Stamp {
    bool exists = false;
    uint64_t written = 0, size = 0;
    bool operator==(const Stamp&) const = default;
};
// False when the file can neither be examined nor told to be absent (access denied, a disconnected drive).
bool stampOf(const wchar_t* path, Stamp& stamp);

class Buffer {
public:
    Buffer() = default;
    explicit Buffer(Pos size);
    ~Buffer();
    Buffer(Buffer&& other) noexcept;
    Buffer& operator=(Buffer&& other) noexcept;
    void reserve(Pos size);
    void resize(Pos size) { size_ = size; }
    // Gives the memory beyond size() back to the system.
    void trim();
    wchar_t* data() { return data_; }
    Pos size() const { return size_; }
    Pos capacity() const { return capacity_; }
    View view() const { return {data_ ? data_ : L"", size_}; }

private:
    wchar_t* data_ = nullptr;
    Pos size_ = 0;
    Pos capacity_ = 0;
};

class Finder {
public:
    Finder(View needle, bool matchCase);
    Pos next(View text, Pos from) const;
    Pos prior(View text, Pos before) const;
    Pos size() const { return static_cast<Pos>(needle_.size()); }
    bool matches(View text) const;

private:
    bool equal(const wchar_t* text) const;

    std::wstring needle_;  // case-folded when case is ignored
    bool matchCase_;
    // The units a match can begin and end with; unused when filtered_ is false.
    wchar_t first_[2]{}, last_[2]{};
    bool filtered_ = false;
};

struct Edit {
    Pos at, count;
    std::wstring insert;
};

struct Revision {
    std::vector<Edit> redo, undo;
    Pos before, after;
    uint64_t oldId, newId;
    size_t bytes;
};

struct LineEdit {
    Pos firstRow = 0, oldEndOffset = 0, newEndRow = 0;
    int64_t offsetDelta = 0, rowDelta = 0;
};

class Document {
public:
    View text() const { return buffer_.view(); }
    Pos length() const { return buffer_.size(); }
    Pos rows() const { return static_cast<Pos>(starts_.size()); }
    Pos start(Pos row) const { return row < rows() ? starts_[row] : length(); }
    Pos end(Pos row) const;
    Pos rowAt(Pos offset) const;
    View line(Pos row) const { return text().substr(start(row), end(row) - start(row)); }
    View eol() const { return newlines[static_cast<int>(newline)]; }
    Pos longestUnits() const { return longestUnits_; }

    // lossy decodes invalid byte sequences as replacement characters instead of failing.
    bool load(const wchar_t* path, Encoding requested, bool lossy = false, Failure* failure = nullptr);
    bool save(const wchar_t* path, Encoding format, Newline breaks, Failure* failure = nullptr);
    void clear();
    void markSaved() { saved_ = serial_; }
    bool dirty() const { return saved_ != serial_; }
    // The text came from a lossy load and no longer matches the file's bytes; cleared by a successful save.
    bool substituted() const { return substituted_; }
    // The last load converted mixed line endings to the majority kind.
    bool unifiedNewlines() const { return unified_; }
    // The file as the last successful load or save left it.
    const Stamp& stamp() const { return stamp_; }
    uint64_t version() const { return serial_; }
    uint64_t textVersion() const { return textVersion_; }
    const LineEdit& lastLineEdit() const { return lastLineEdit_; }
    bool canUndo() const { return cursor_ != 0; }
    bool canRedo() const { return cursor_ < history_.size(); }
    Pos undo();
    Pos redo();
    void edit(std::vector<Edit> edits, Pos before, Pos after);
    Pos replaceAll(const Finder& finder, View replacement, Pos before);
    void convertNewlines(Newline breaks);

    Encoding encoding = Encoding::Utf8;
    Newline newline = Newline::CrLf;

private:
    void apply(const std::vector<Edit>& edits);
    Revision makeRevision(std::vector<Edit> edits, Pos before, Pos after, size_t cost);
    void remember(Revision revision);
    void resetHistory();
    void install(Buffer buffer);

    Buffer buffer_;
    std::vector<Pos> starts_{0};
    Pos longestUnits_ = 0;
    uint64_t textVersion_ = 0;
    LineEdit lastLineEdit_;
    std::vector<Revision> history_;
    size_t cursor_ = 0, used_ = 0;
    uint64_t serial_ = 0, saved_ = 0, generation_ = 0;
    bool substituted_ = false, unified_ = false;
    Stamp stamp_;
};

}
