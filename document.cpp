#include "document.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <stdexcept>
#include <utility>
#include <emmintrin.h>

namespace pad {
namespace {

constexpr size_t historyLimit = 32 * 1024 * 1024;
constexpr size_t historyCount = 1024;
constexpr DWORD chunk = 4 * 1024 * 1024;

struct File {
    HANDLE handle;
    ~File() { close(); }
    bool close() {
        if (handle == INVALID_HANDLE_VALUE) return true;
        return CloseHandle(std::exchange(handle, INVALID_HANDLE_VALUE)) != 0;
    }
};

struct Mapping {
    const char* data;
    ~Mapping() { if (data) UnmapViewOfFile(data); }
};

struct TempFile {
    const std::wstring& path;
    bool active = true;
    ~TempFile() { if (active) DeleteFileW(path.c_str()); }
};

Pos checkedSize(int64_t n) {
    if (n < 0 || n > maxText) throw std::length_error("document size");
    return static_cast<Pos>(n);
}

template<class Callback>
void visitBreaks(View text, Callback callback) {
    const auto cr = _mm_set1_epi16(L'\r');
    const auto lf = _mm_set1_epi16(L'\n');
    const Pos n = static_cast<Pos>(text.size());
    for (Pos p = 0; p < n;) {
        if (n - p >= 8) {
            const auto units = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data() + p));
            unsigned mask = _mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi16(units, cr), _mm_cmpeq_epi16(units, lf)));
            if (!mask) { p += 8; continue; }
            unsigned long first;
            _BitScanForward(&first, mask);
            p += first / 2;
        }
        const Pos at = p++;
        if (text[at] == L'\r') {
            const bool pair = p < n && text[p] == L'\n';
            p += pair;
            callback(at, p, pair ? Newline::CrLf : Newline::Cr);
        } else if (text[at] == L'\n') {
            callback(at, p, Newline::Lf);
        }
    }
}

std::vector<Pos> indexLines(View text, Pos& longest) {
    std::vector<Pos> starts{0};
    longest = 0;
    visitBreaks(text, [&](Pos at, Pos after, Newline) {
        longest = std::max(longest, at - starts.back());
        starts.push_back(after);
    });
    longest = std::max(longest, static_cast<Pos>(text.size()) - starts.back());
    return starts;
}

void append(wchar_t*& output, View source) {
    if (source.empty()) return;
    std::memcpy(output, source.data(), source.size() * sizeof(wchar_t));
    output += source.size();
}

Buffer converted(View source, Newline ending, Pos breaks, Pos oldLength) {
    const View eol = newlines[static_cast<int>(ending)];
    Buffer buffer(checkedSize(source.size() - oldLength + uint64_t(breaks) * eol.size()));
    wchar_t* out = buffer.data();
    Pos from = 0;
    visitBreaks(source, [&](Pos at, Pos after, Newline) {
        append(out, source.substr(from, at - from));
        append(out, eol);
        from = after;
    });
    append(out, source.substr(from));
    return buffer;
}

bool stampOf(HANDLE file, Stamp& stamp) {
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info)) return false;
    stamp.exists = true;
    stamp.written = uint64_t(info.ftLastWriteTime.dwHighDateTime) << 32 | info.ftLastWriteTime.dwLowDateTime;
    stamp.size = uint64_t(info.nFileSizeHigh) << 32 | info.nFileSizeLow;
    return true;
}

bool write(HANDLE file, const char* data, DWORD size) {
    DWORD written;
    return size == 0 || (WriteFile(file, data, size, &written, nullptr) && written == size);
}

// How CompareStringOrdinal equates UTF-16 units when it ignores case, as tables: fold maps every unit to one
// representative of its set of equal units, partner to the other unit of a set of two (or to itself).
// large is set if some set has more than two units. Without initializers, so that the tables take no room in the
// executable file.
struct Folding {
    wchar_t fold[65536], partner[65536];
    bool large;
};

const Folding& folding() {
    static Folding tables;
    static const bool ready = [] {
        static wchar_t order[65536];
        for (unsigned c = 0; c < 65536; ++c) order[c] = static_cast<wchar_t>(c);
        auto compare = [](wchar_t a, wchar_t b) { return CompareStringOrdinal(&a, 1, &b, 1, TRUE); };
        std::sort(order, order + 65536, [&](wchar_t a, wchar_t b) { return compare(a, b) == CSTR_LESS_THAN; });
        for (unsigned from = 0; from < 65536;) {
            unsigned to = from + 1;
            while (to < 65536 && compare(order[from], order[to]) == CSTR_EQUAL) ++to;
            const wchar_t lowest = *std::min_element(order + from, order + to);
            for (unsigned i = from; i < to; ++i) {
                tables.fold[order[i]] = lowest;
                tables.partner[order[i]] = to - from == 2 ? order[from + to - 1 - i] : order[i];
            }
            if (to - from > 2) tables.large = true;
            from = to;
        }
        return true;
    }();
    (void)ready;
    return tables;
}

// Both converters below hand only the stretches that contain non-ASCII text to Windows and copy ASCII
// themselves. A stretch begins and ends on a character boundary, and ASCII up to this long between two
// non-ASCII bytes stays inside it so that mixed text does not cost one call per character.
constexpr int asciiGap = 16, maxStretch = 64 * 1024;

// Strict decoding of UTF-8 or CP932 into out, which has room for one unit per byte. Returns the number of
// units, or 0 when the bytes are not valid. Holds no C++ objects: it runs inside __try.
int decodeRuns(UINT cp, const char* bytes, int size, wchar_t* out) {
    const auto* in = reinterpret_cast<const unsigned char*>(bytes);
    const __m128i zero = _mm_setzero_si128();
    int i = 0, o = 0;
    while (i < size) {
        while (size - i >= 16) {
            const __m128i block = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i));
            if (_mm_movemask_epi8(block)) break;
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + o), _mm_unpacklo_epi8(block, zero));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + o + 8), _mm_unpackhi_epi8(block, zero));
            i += 16;
            o += 16;
        }
        while (i < size && in[i] < 0x80) out[o++] = in[i++];
        if (i == size) break;
        // The stretch runs to the last non-ASCII byte that has more than asciiGap ASCII bytes after it, or
        // to the end. In CP932 the byte after that one may be its trail byte and belongs to the stretch
        // too; the byte after that starts a character either way, because no ASCII byte is a lead byte.
        // A long stretch ends at the first ASCII byte instead, so that text in the wrong encoding is
        // rejected after one stretch and not after a pass over the whole file.
        int last = i, at = i + 1;
        bool cut = false;
        while (at < size) {
            if (at - last > (at - i < maxStretch ? asciiGap : 1)) { cut = true; break; }
            if (size - at >= 16) {
                unsigned long bit;
                if (_BitScanReverse(&bit, _mm_movemask_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in + at))))) last = at + bit;
                at += 16;
            } else {
                if (in[at] >= 0x80) last = at;
                ++at;
            }
        }
        const int end = cut ? std::min(size, last + (cp == 932 ? 2 : 1)) : size;
        const int made = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, bytes + i, end - i, out + o, size - o);
        if (!made) return 0;
        i = end;
        o += made;
    }
    return o;
}

// Encodes text as UTF-8 or CP932 the way one WideCharToMultiByte call over all of it would. Returns the
// number of bytes, or 0 on failure; loss reports a character CP932 cannot represent exactly.
int encodeRuns(UINT cp, const wchar_t* text, int size, char* out, int capacity, bool& loss) {
    const bool legacy = cp == 932;
    const __m128i high = _mm_set1_epi16(static_cast<short>(0xff80));
    int i = 0, o = 0;
    loss = false;
    while (i < size) {
        while (size - i >= 16 && capacity - o >= 16) {
            const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text + i));
            const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text + i + 8));
            if (_mm_movemask_epi8(_mm_cmpeq_epi16(_mm_and_si128(_mm_or_si128(a, b), high), _mm_setzero_si128())) != 0xffff) break;
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + o), _mm_packus_epi16(a, b));
            i += 16;
            o += 16;
        }
        while (i < size && text[i] < 0x80 && o < capacity) out[o++] = static_cast<char>(text[i++]);
        if (i == size) break;
        if (o == capacity) return 0;
        int end = i;
        for (;;) {
            while (end < size && text[end] >= 0x80) ++end;
            int next = end;
            while (next < size && next - end < asciiGap && text[next] < 0x80) ++next;
            if (next == size || text[next] < 0x80) break;
            end = next;
        }
        BOOL lost = FALSE;
        const int made = WideCharToMultiByte(cp, legacy ? WC_NO_BEST_FIT_CHARS : 0, text + i, end - i,
            out + o, capacity - o, nullptr, legacy ? &lost : nullptr);
        if (!made) return 0;
        if (lost) loss = true;
        i = end;
        o += made;
    }
    return o;
}

bool plainAscii(const wchar_t* text) {
    const auto chars = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text));
    const auto nonAscii = _mm_and_si128(chars, _mm_set1_epi16(static_cast<short>(0xff80)));
    return _mm_movemask_epi8(_mm_cmpeq_epi16(nonAscii, _mm_setzero_si128())) == 0xffff &&
        !_mm_movemask_epi8(_mm_cmpeq_epi16(chars, _mm_set1_epi16(L'\t')));
}

bool boundary(View text, Pos at) {
    return at == 0 || at == text.size() ||
        (!(high(text[at - 1]) && low(text[at])) && !(text[at - 1] == L'\r' && text[at] == L'\n'));
}

bool fail(Failure& failure, Reason reason, DWORD code = 0) {
    failure.reason = reason;
    failure.code = code;
    return false;
}

// Reading a mapped view raises EXCEPTION_IN_PAGE_ERROR when the underlying I/O fails (a network drive
// disconnects, media is removed). These wrappers hold no C++ objects, so __try needs no unwinding.
int pageFault(DWORD code) { return code == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH; }

bool guardedCopy(void* to, const void* from, size_t size) {
    __try { std::memcpy(to, from, size); return true; }
    __except (pageFault(GetExceptionCode())) { return false; }
}

bool guardedDecodeRuns(UINT cp, const char* bytes, int size, wchar_t* out, int& count) {
    __try { count = decodeRuns(cp, bytes, size, out); return true; }
    __except (pageFault(GetExceptionCode())) { return false; }
}

bool guardedDecode(UINT cp, DWORD flags, const char* bytes, int size, wchar_t* out, int capacity, int& count) {
    __try { count = MultiByteToWideChar(cp, flags, bytes, size, out, capacity); return true; }
    __except (pageFault(GetExceptionCode())) { return false; }
}

// The first character of text that CP932 cannot represent exactly.
Pos firstUnmappable(View text) {
    char bytes[16];
    for (Pos p = 0; p < text.size();) {
        const Pos next = step(text, p);
        BOOL loss = FALSE;
        if (!WideCharToMultiByte(932, WC_NO_BEST_FIT_CHARS, text.data() + p, static_cast<int>(next - p),
            bytes, sizeof(bytes), nullptr, &loss) || loss) return p;
        p = next;
    }
    return absent;
}

// Copies the finished temporary file over destination in place, so hard links, reparse points and
// handles other processes hold stay attached to the same file.
bool overwrite(TempFile& temporary, const wchar_t* destination, Failure& failure) {
    std::vector<char> data(chunk);
    File source{CreateFileW(temporary.path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    if (source.handle == INVALID_HANDLE_VALUE) return fail(failure, Reason::Write, GetLastError());
    File target{CreateFileW(destination, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (target.handle == INVALID_HANDLE_VALUE) return fail(failure, Reason::Write, GetLastError());
    bool touched = false, ok = true;
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(source.handle, data.data(), chunk, &read, nullptr)) { ok = false; break; }
        if (!read) break;
        touched = true;
        if (!write(target.handle, data.data(), read)) { ok = false; break; }
    }
    if (ok) {
        touched = true;
        ok = SetEndOfFile(target.handle) && FlushFileBuffers(target.handle);
    }
    DWORD error = ok ? 0 : GetLastError();
    if (!target.close() && ok) { ok = false; error = GetLastError(); }
    if (!ok) {
        // Once the destination is partly rewritten, the temporary file is the only complete copy.
        if (touched) { temporary.active = false; failure.kept = temporary.path; }
        return fail(failure, Reason::Write, error);
    }
    source.close();
    return true;
}

bool replaceWith(TempFile& temporary, const wchar_t* destination, Failure& failure) {
    auto move = [&] {
        if (!MoveFileExW(temporary.path.c_str(), destination, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return false;
        temporary.active = false;
        return true;
    };
    const DWORD attributes = GetFileAttributesW(destination);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            return move() || fail(failure, Reason::Write, GetLastError());
    }
    bool linked = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
    if (!linked) {
        File probe{CreateFileW(destination, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        BY_HANDLE_FILE_INFORMATION info;
        linked = probe.handle != INVALID_HANDLE_VALUE && GetFileInformationByHandle(probe.handle, &info) && info.nNumberOfLinks > 1;
    }
    if (!linked) {
        // ReplaceFileW keeps the destination's attributes, alternate streams, ACL and creation time.
        if (ReplaceFileW(destination, temporary.path.c_str(), nullptr, 0, nullptr, nullptr)) {
            temporary.active = false;
            return true;
        }
        const DWORD error = GetLastError();
        if (GetFileAttributesW(destination) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) {
            // ERROR_UNABLE_TO_MOVE_REPLACEMENT: the old file is gone and only the temporary file holds the text.
            if (move()) return true;
            temporary.active = false;
            failure.kept = temporary.path;
            return fail(failure, Reason::Write, error);
        }
    }
    return overwrite(temporary, destination, failure);
}

}

bool stampOf(const wchar_t* path, Stamp& stamp) {
    stamp = {};
    // Asking for the attributes alone succeeds whatever sharing other handles allow, and follows links as load does.
    File file{CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, 0, nullptr)};
    if (file.handle != INVALID_HANDLE_VALUE) return stampOf(file.handle, stamp);
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

bool wellFormed(View text) {
    for (size_t p = 0; p < text.size(); ++p) {
        if (high(text[p]) && p + 1 < text.size() && low(text[p + 1])) ++p;
        else if (high(text[p]) || low(text[p])) return false;
    }
    return true;
}

Pos makeWellFormed(std::wstring& text) {
    Pos count = 0;
    for (size_t p = 0; p < text.size(); ++p) {
        if (high(text[p]) && p + 1 < text.size() && low(text[p + 1])) ++p;
        else if (high(text[p]) || low(text[p])) { text[p] = 0xfffd; ++count; }
    }
    return count;
}

bool high(wchar_t c) { return c >= 0xd800 && c <= 0xdbff; }
bool low(wchar_t c) { return c >= 0xdc00 && c <= 0xdfff; }

Pos step(View text, Pos at) {
    if (at >= text.size()) return static_cast<Pos>(text.size());
    if (at + 1 < text.size() && ((high(text[at]) && low(text[at + 1])) ||
        (text[at] == L'\r' && text[at + 1] == L'\n'))) return at + 2;
    return at + 1;
}

Pos previous(View text, Pos at) {
    return at == 0 ? 0 : at - (boundary(text, at - 1) ? 1 : 2);
}

Pos cellWidth(wchar_t c, Pos column, unsigned tabs) {
    if (c == L'\t') return tabs - column % tabs;
    return c < 0x80 || (c >= 0xff61 && c <= 0xff9f) ? 1 : 2;
}

Pos columnOf(View text, Pos units, unsigned tabs, Pos initial) {
    Pos col = initial;
    for (Pos p = 0; p < units;) {
        if (col >= maxColumn - 8) return maxColumn;
        if (units - p >= 8 && plainAscii(text.data() + p)) { p += 8; col += 8; }
        else { col += cellWidth(text[p], col, tabs); p = step(text, p); }
    }
    return col;
}

Pos offsetAt(View text, Pos column, unsigned tabs, bool nearest, Pos* visual, Pos initial) {
    Pos col = initial, p = 0;
    while (p < text.size() && col < column) {
        if (text.size() - p >= 8 && column - col >= 8 && plainAscii(text.data() + p)) { p += 8; col += 8; continue; }
        const Pos next = col + cellWidth(text[p], col, tabs);
        if (next > column && (!nearest || column - col < next - column)) break;
        col = next;
        p = step(text, p);
    }
    if (visual) *visual = col;
    return p;
}

std::wstring normalize(View text, Newline newline) {
    std::wstring output;
    output.reserve(text.size());
    Pos from = 0;
    visitBreaks(text, [&](Pos at, Pos after, Newline) {
        output.append(text.substr(from, at - from));
        output.append(newlines[static_cast<int>(newline)]);
        from = after;
    });
    output.append(text.substr(from));
    return output;
}

std::wstring unescape(View text, Newline newline) {
    std::wstring output;
    output.reserve(text.size());
    for (size_t p = 0; p < text.size(); ++p) {
        if (text[p] == L'\\' && p + 1 < text.size()) {
            switch (text[p + 1]) {
            case L'n': output.append(newlines[static_cast<int>(newline)]); ++p; continue;
            case L't': output += L'\t'; ++p; continue;
            case L'\\': output += L'\\'; ++p; continue;
            }
        }
        output += text[p];
    }
    return output;
}

Buffer::Buffer(Pos size) { reserve(size); size_ = size; }
Buffer::~Buffer() { if (data_) VirtualFree(data_, 0, MEM_RELEASE); }
Buffer::Buffer(Buffer&& other) noexcept { *this = std::move(other); }

Buffer& Buffer::operator=(Buffer&& other) noexcept {
    std::swap(data_, other.data_);
    std::swap(size_, other.size_);
    std::swap(capacity_, other.capacity_);
    return *this;
}

void Buffer::trim() {
    if (!data_) return;
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    const size_t page = system.dwPageSize;
    const size_t used = (size_t(size_) * sizeof(wchar_t) + page - 1) / page * page;
    const size_t total = size_t(capacity_) * sizeof(wchar_t);
    if (!used || used >= total) return;
    if (VirtualFree(reinterpret_cast<char*>(data_) + used, total - used, MEM_DECOMMIT))
        capacity_ = static_cast<Pos>(used / sizeof(wchar_t));
}

void Buffer::reserve(Pos size) {
    if (size <= capacity_) return;
    auto* memory = static_cast<wchar_t*>(VirtualAlloc(nullptr, size_t(size) * sizeof(wchar_t),
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!memory) throw std::bad_alloc();
    if (size_) std::memcpy(memory, data_, size_t(size_) * sizeof(wchar_t));
    if (data_) VirtualFree(data_, 0, MEM_RELEASE);
    data_ = memory;
    capacity_ = size;
}

Finder::Finder(View needle, bool matchCase) : needle_(needle), matchCase_(matchCase) {
    if (needle_.empty()) return;
    first_[0] = first_[1] = needle_.front();
    last_[0] = last_[1] = needle_.back();
    filtered_ = true;
    if (matchCase) return;
    const Folding& tables = folding();
    first_[1] = tables.partner[first_[0]];
    last_[1] = tables.partner[last_[0]];
    filtered_ = !tables.large;
    for (wchar_t& c : needle_) c = tables.fold[c];
}

// text has at least size() units.
bool Finder::equal(const wchar_t* text) const {
    if (matchCase_) return !std::memcmp(text, needle_.data(), needle_.size() * sizeof(wchar_t));
    const wchar_t* fold = folding().fold;
    for (size_t p = 0; p < needle_.size(); ++p) if (fold[text[p]] != needle_[p]) return false;
    return true;
}

bool Finder::matches(View text) const {
    return size() && text.size() == size() && equal(text.data());
}

Pos Finder::next(View text, Pos from) const {
    const Pos n = size();
    if (!n || from > text.size() || n > text.size() - from) return absent;
    const Pos limit = static_cast<Pos>(text.size()) - n;
    const wchar_t* data = text.data();
    auto hit = [&](Pos p) { return equal(data + p) && boundary(text, p) && boundary(text, p + n); };
    Pos p = from;
    if (filtered_) {
        // Eight positions at a time: only those where both the first and the last unit fit are compared in full.
        const auto first0 = _mm_set1_epi16(first_[0]), first1 = _mm_set1_epi16(first_[1]);
        const auto last0 = _mm_set1_epi16(last_[0]), last1 = _mm_set1_epi16(last_[1]);
        while (limit - p >= 7) {
            const auto head = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + p));
            const auto tail = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + p + n - 1));
            const auto fits = _mm_and_si128(
                _mm_or_si128(_mm_cmpeq_epi16(head, first0), _mm_cmpeq_epi16(head, first1)),
                _mm_or_si128(_mm_cmpeq_epi16(tail, last0), _mm_cmpeq_epi16(tail, last1)));
            unsigned mask = _mm_movemask_epi8(fits) & 0x5555u;
            while (mask) {
                unsigned long bit;
                _BitScanForward(&bit, mask);
                if (hit(p + bit / 2)) return p + bit / 2;
                mask &= mask - 1;
            }
            p += 8;
            if (p > limit) return absent;
        }
    }
    for (; p <= limit; ++p) if (hit(p)) return p;
    return absent;
}

Pos Finder::prior(View text, Pos before) const {
    if (!size() || text.size() < size() || !before) return absent;
    Pos p = std::min(before - 1, static_cast<Pos>(text.size()) - size());
    for (;;) {
        if (equal(text.data() + p) && boundary(text, p) && boundary(text, p + size())) return p;
        if (!p--) break;
    }
    return absent;
}

Pos Document::end(Pos row) const {
    Pos at = start(row + 1);
    if (row + 1 < rows()) {
        if (text()[--at] == L'\n' && at > start(row) && text()[at - 1] == L'\r') --at;
    }
    return at;
}

Pos Document::rowAt(Pos offset) const {
    return static_cast<Pos>(std::upper_bound(starts_.begin(), starts_.end(), offset) - starts_.begin() - 1);
}

void Document::install(Buffer buffer) {
    Pos longest;
    auto starts = indexLines(buffer.view(), longest);
    buffer_ = std::move(buffer);
    starts_ = std::move(starts);
    longestUnits_ = longest;
    lastLineEdit_ = {};
    ++textVersion_;
}

void Document::resetHistory() {
    history_.clear();
    cursor_ = used_ = 0;
    serial_ = ++generation_;
}

void Document::clear() {
    install(Buffer{});
    newline = Newline::CrLf;
    encoding = Encoding::Utf8;
    resetHistory();
    markSaved();
    substituted_ = unified_ = false;
    stamp_ = {};
}

bool Document::load(const wchar_t* path, Encoding requested, bool lossy, Failure* failure) {
    Failure ignored;
    Failure& result = failure ? *failure : ignored;
    result = {};
    File file{CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    if (file.handle == INVALID_HANDLE_VALUE) return fail(result, Reason::Open, GetLastError());
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file.handle, &size)) return fail(result, Reason::Open, GetLastError());
    if (size.QuadPart < 0 || size.QuadPart > maxText) return fail(result, Reason::TooLarge);
    // Taken before the bytes are read, so that a write during the read shows as a change afterwards.
    Stamp opened;
    stampOf(file.handle, opened);
    Encoding format = requested == Encoding::Auto ? Encoding::Utf8 : requested;
    bool replaced = false;
    Buffer decoded;
    if (size.QuadPart) {
        const HANDLE section = CreateFileMappingW(file.handle, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!section) return fail(result, Reason::Open, GetLastError());
        File map{section};
        Mapping bytes{static_cast<const char*>(MapViewOfFile(map.handle, FILE_MAP_READ, 0, 0, size.QuadPart))};
        if (!bytes.data) return fail(result, Reason::Open, GetLastError());
        const char* begin = bytes.data;
        int byteCount = static_cast<int>(size.QuadPart);
        char head[3]{};
        if (!guardedCopy(head, begin, std::min(byteCount, 3))) return fail(result, Reason::Open, ERROR_READ_FAULT);
        const bool wide = byteCount >= 2 && head[0] == '\xff' && head[1] == '\xfe';
        const bool bigEndian = byteCount >= 2 && head[0] == '\xfe' && head[1] == '\xff';
        if (wide && requested == Encoding::Auto) format = Encoding::Utf16Le;
        if (bigEndian || wide != (format == Encoding::Utf16Le)) return fail(result, Reason::Utf16);
        const bool bom = byteCount >= 3 && !std::memcmp(head, "\xef\xbb\xbf", 3);
        if (bom && format != Encoding::Cp932) {
            if (requested == Encoding::Auto) format = Encoding::Bom;
            begin += 3;
            byteCount -= 3;
        }
        if (wide) {
            // The buffer holds UTF-16 LE too, so the bytes are copied as they are, unpaired surrogates included.
            const bool odd = byteCount % 2 != 0;
            if (odd && !lossy) return fail(result, Reason::Invalid);
            const Pos count = static_cast<Pos>(byteCount / 2 - 1);
            decoded = Buffer(count + odd);
            if (count && !guardedCopy(decoded.data(), begin + 2, size_t(count) * sizeof(wchar_t)))
                return fail(result, Reason::Open, ERROR_READ_FAULT);
            if (odd) decoded.data()[count] = L'\xfffd';
            replaced = odd;
        } else if (byteCount) {
            UINT cp = format == Encoding::Cp932 ? 932 : CP_UTF8;
            DWORD flags = MB_ERR_INVALID_CHARS;
            int count = 0;
            // Neither encoding makes more units than there are bytes, so valid text is decoded in one pass
            // into a buffer that large. Whatever that pass does not accept, and any text when there is no
            // memory for such a buffer, goes through the whole-buffer conversion below, which decides.
            Buffer direct;
            try { direct = Buffer(static_cast<Pos>(byteCount)); } catch (const std::bad_alloc&) {}
            if (direct.capacity()) {
                if (!guardedDecodeRuns(cp, begin, byteCount, direct.data(), count)) return fail(result, Reason::Open, ERROR_READ_FAULT);
                if (!count && requested == Encoding::Auto && !bom) {
                    // Text that is valid CP932 is never decoded lossily as UTF-8, even when lossy is allowed.
                    if (!guardedDecodeRuns(932, begin, byteCount, direct.data(), count)) return fail(result, Reason::Open, ERROR_READ_FAULT);
                    if (count) { cp = 932; format = Encoding::Cp932; }
                }
                if (count) {
                    direct.resize(static_cast<Pos>(count));
                    direct.trim();
                    decoded = std::move(direct);
                }
                direct = Buffer();
            }
            if (!count) {
                if (!guardedDecode(cp, flags, begin, byteCount, nullptr, 0, count)) return fail(result, Reason::Open, ERROR_READ_FAULT);
                if (!count && requested == Encoding::Auto && !bom) {
                    if (!guardedDecode(932, flags, begin, byteCount, nullptr, 0, count)) return fail(result, Reason::Open, ERROR_READ_FAULT);
                    if (count) { cp = 932; format = Encoding::Cp932; }
                }
                if (!count && lossy) {
                    flags = 0;
                    replaced = true;
                    if (!guardedDecode(cp, flags, begin, byteCount, nullptr, 0, count)) return fail(result, Reason::Open, ERROR_READ_FAULT);
                }
                if (!count) return fail(result, Reason::Invalid);
                decoded = Buffer(count);
                int written = 0;
                if (!guardedDecode(cp, flags, begin, byteCount, decoded.data(), count, written)) return fail(result, Reason::Open, ERROR_READ_FAULT);
                if (written != count) return fail(result, Reason::Invalid);
            }
        }
    }
    std::array<Pos, 3> counts{};
    Pos units = 0;
    visitBreaks(decoded.view(), [&](Pos at, Pos after, Newline kind) {
        ++counts[static_cast<int>(kind)];
        units += after - at;
    });
    const int majority = static_cast<int>(std::max_element(counts.begin(), counts.end()) - counts.begin());
    const Newline ending = static_cast<Newline>(majority);
    const bool mixed = counts[majority] * newlines[majority].size() != units ||
        std::count_if(counts.begin(), counts.end(), [](Pos n) { return n != 0; }) > 1;
    if (mixed) decoded = converted(decoded.view(), ending, counts[0] + counts[1] + counts[2], units);
    install(std::move(decoded));
    encoding = format;
    newline = ending;
    resetHistory();
    markSaved();
    // The buffer no longer matches the file, so no serial counts as saved until the next save.
    if (mixed) saved_ = UINT64_MAX;
    substituted_ = replaced;
    unified_ = mixed;
    stamp_ = opened;
    return true;
}

bool Document::save(const wchar_t* path, Encoding format, Newline breaks, Failure* failure) {
    Failure ignored;
    Failure& result = failure ? *failure : ignored;
    result = {};
    const std::wstring destination(path);
    const size_t slash = destination.find_last_of(L"\\/");
    const std::wstring directory = slash == std::wstring::npos ? L"" : destination.substr(0, slash + 1);
    static LONG counter = 0;
    std::wstring temporary;
    File file{INVALID_HANDLE_VALUE};
    for (int attempt = 0; attempt < 24; ++attempt) {
        temporary = directory + L".tpadlike-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(InterlockedIncrement(&counter)) + L".tmp";
        file.handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file.handle != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_EXISTS) break;
    }
    if (file.handle == INVALID_HANDLE_VALUE) return fail(result, Reason::Write, GetLastError());
    // The handle must close before cleanup on every failed conversion or write.
    TempFile cleanup{temporary};
    File output{std::exchange(file.handle, INVALID_HANDLE_VALUE)};
    if (format == Encoding::Bom && !write(output.handle, "\xef\xbb\xbf", 3)) return fail(result, Reason::Write, GetLastError());
    const bool wide = format == Encoding::Utf16Le;
    if (wide && !write(output.handle, "\xff\xfe", 2)) return fail(result, Reason::Write, GetLastError());
    const bool legacy = format == Encoding::Cp932;
    const UINT cp = legacy ? 932 : CP_UTF8;
    std::vector<char> bytes(wide ? 0 : chunk * 4);
    const View source = text();
    for (Pos from = 0; from < source.size();) {
        Pos to = std::min<Pos>(static_cast<Pos>(source.size()), from + chunk);
        if (!boundary(source, to)) --to;
        View segment = source.substr(from, to - from);
        std::wstring convertedText;
        if (breaks != newline) {
            convertedText = normalize(segment, breaks);
            segment = convertedText;
        }
        if (wide) {
            if (!write(output.handle, reinterpret_cast<const char*>(segment.data()), static_cast<DWORD>(segment.size() * sizeof(wchar_t))))
                return fail(result, Reason::Write, GetLastError());
            from = to;
            continue;
        }
        // UTF-8 without WC_ERR_INVALID_CHARS writes an unpaired surrogate as U+FFFD (EF BF BD).
        bool loss = false;
        const int count = encodeRuns(cp, segment.data(), static_cast<int>(segment.size()),
            bytes.data(), static_cast<int>(bytes.size()), loss);
        if (loss) {
            const Pos at = firstUnmappable(source.substr(from, to - from));
            result.offset = at == absent ? from : from + at;
            return fail(result, Reason::Unmappable);
        }
        if (!count || !write(output.handle, bytes.data(), count)) return fail(result, Reason::Write, GetLastError());
        from = to;
    }
    if (!FlushFileBuffers(output.handle)) return fail(result, Reason::Write, GetLastError());
    if (!output.close()) return fail(result, Reason::Write, GetLastError());
    if (!replaceWith(cleanup, path, result)) return false;
    stampOf(path, stamp_);
    substituted_ = false;
    markSaved();
    return true;
}

void Document::apply(const std::vector<Edit>& edits) {
    const View source = text();
    int64_t finalLength = length();
    for (const auto& edit : edits) finalLength += int64_t(edit.insert.size()) - edit.count;
    const Pos size = checkedSize(finalLength);
    if (edits.size() == 1) {
        const auto& edit = edits.front();
        const Pos after = edit.at + edit.count;
        const Pos first = rowAt(edit.at) + 1;
        const Pos last = rowAt(after) + 1;
        const Pos oldEnd = start(last);
        const int64_t delta = finalLength - length();
        std::vector<Pos> added;
        visitBreaks(edit.insert, [&](Pos, Pos end, Newline) { added.push_back(edit.at + end); });
        const size_t newCount = starts_.size() - (last - first) + added.size();
        starts_.reserve(newCount);
        if (!buffer_.capacity() || size > buffer_.capacity()) {
            buffer_.reserve(static_cast<Pos>(std::max<int64_t>(size,
                std::min<int64_t>(maxText, int64_t(length()) + std::min<Pos>(length() / 2 + 64, 8 * 1024 * 1024)))));
        }
        wchar_t* data = buffer_.data();
        std::memmove(data + edit.at + edit.insert.size(), data + after, size_t(length() - after) * sizeof(wchar_t));
        if (!edit.insert.empty()) std::memcpy(data + edit.at, edit.insert.data(), edit.insert.size() * sizeof(wchar_t));
        buffer_.resize(size);
        if (delta) for (size_t i = last; i < starts_.size(); ++i) starts_[i] = static_cast<Pos>(starts_[i] + delta);
        starts_.erase(starts_.begin() + first, starts_.begin() + last);
        starts_.insert(starts_.begin() + first, added.begin(), added.end());
        const Pos newEnd = first + static_cast<Pos>(added.size());
        for (Pos row = first - 1; row < newEnd; ++row)
            longestUnits_ = std::max(longestUnits_, end(row) - start(row));
        lastLineEdit_ = {first - 1, oldEnd, newEnd, delta, int64_t(newEnd) - last};
        ++textVersion_;
        return;
    }
    Buffer result(size);
    wchar_t* dest = result.data();
    Pos from = 0;
    for (const auto& edit : edits) {
        append(dest, source.substr(from, edit.at - from));
        append(dest, edit.insert);
        from = edit.at + edit.count;
    }
    append(dest, source.substr(from));
    install(std::move(result));
}

Revision Document::makeRevision(std::vector<Edit> edits, Pos before, Pos after, size_t cost) {
    Revision revision{std::move(edits), {}, before, after, serial_, generation_ + 1, cost};
    revision.undo.reserve(revision.redo.size());
    int64_t delta = 0;
    for (const auto& e : revision.redo) {
        const Pos inserted = checkedSize(e.insert.size());
        revision.undo.push_back({checkedSize(e.at + delta), inserted, std::wstring(text().substr(e.at, e.count))});
        delta += int64_t(inserted) - e.count;
    }
    if (history_.capacity() < historyCount) history_.reserve(historyCount);
    return revision;
}

void Document::remember(Revision revision) {
    for (size_t i = cursor_; i < history_.size(); ++i) used_ -= history_[i].bytes;
    history_.resize(cursor_);
    while (used_ + revision.bytes > historyLimit || history_.size() >= historyCount) {
        used_ -= history_.front().bytes;
        history_.erase(history_.begin());
    }
    serial_ = generation_ = revision.newId;
    used_ += revision.bytes;
    history_.push_back(std::move(revision));
    cursor_ = history_.size();
}

void Document::edit(std::vector<Edit> edits, Pos before, Pos after) {
    std::erase_if(edits, [&](const Edit& e) { return text().substr(e.at, e.count) == e.insert; });
    if (edits.empty()) return;
    size_t cost = edits.size() * sizeof(Edit) * 2;
    for (const auto& e : edits) cost += (e.count + e.insert.size()) * sizeof(wchar_t);
    if (cost > historyLimit) {
        apply(edits);
        resetHistory();
        return;
    }
    auto revision = makeRevision(std::move(edits), before, after, cost);
    apply(revision.redo);
    remember(std::move(revision));
}

Pos Document::undo() {
    if (!canUndo()) return absent;
    const auto& revision = history_[cursor_ - 1];
    apply(revision.undo);
    --cursor_;
    serial_ = revision.oldId;
    return revision.before;
}

Pos Document::redo() {
    if (!canRedo()) return absent;
    const auto& revision = history_[cursor_];
    apply(revision.redo);
    ++cursor_;
    serial_ = revision.newId;
    return revision.after;
}

Pos Document::replaceAll(const Finder& finder, View replacement, Pos before) {
    const View source = text();
    constexpr size_t storedLimit = 16 * 1024 * 1024;
    std::vector<Pos> hits;
    Pos count = 0;
    bool changesText = replacement.size() != finder.size();
    for (Pos p = finder.next(source, 0); p != absent; p = finder.next(source, p + finder.size())) {
        if (!changesText && source.substr(p, finder.size()) != replacement) changesText = true;
        if (++count <= storedLimit) hits.push_back(p);
        else if (count == storedLimit + 1) std::vector<Pos>().swap(hits);
    }
    if (!count || !changesText) return count;
    const Pos size = checkedSize(length() + int64_t(count) * (int64_t(replacement.size()) - finder.size()));
    const size_t cost = count * (sizeof(Edit) * 2 + (finder.size() + replacement.size()) * sizeof(wchar_t));
    Revision revision{};
    if (cost <= historyLimit) {
        std::vector<Edit> edits;
        edits.reserve(hits.size());
        for (Pos at : hits) edits.push_back({at, finder.size(), std::wstring(replacement)});
        revision = makeRevision(std::move(edits), before, 0, cost);
    }
    constexpr View breaks = L"\r\n";
    if (!hits.empty() && source.substr(hits.front(), finder.size()).find_first_of(breaks) == View::npos &&
        replacement.find_first_of(breaks) == View::npos) {
        // No line break is added or removed, so the text is rewritten where it is and the line index is
        // shifted, without a second copy of the document. Nothing after reserve() can fail.
        const Pos n = finder.size(), m = static_cast<Pos>(replacement.size()), oldLength = length();
        buffer_.reserve(size);
        wchar_t* data = buffer_.data();
        const size_t unit = sizeof(wchar_t);
        if (m <= n) {
            Pos to = hits.front();
            for (size_t i = 0; i < hits.size(); ++i) {
                std::memcpy(data + to, replacement.data(), m * unit);
                to += m;
                const Pos kept = hits[i] + n, stop = i + 1 < hits.size() ? hits[i + 1] : oldLength;
                if (to != kept) std::memmove(data + to, data + kept, (stop - kept) * unit);
                to += stop - kept;
            }
        } else {
            Pos to = size, stop = oldLength;
            for (size_t i = hits.size(); i-- > 0;) {
                const Pos kept = hits[i] + n;
                to -= stop - kept;
                std::memmove(data + to, data + kept, (stop - kept) * unit);
                to -= m;
                std::memcpy(data + to, replacement.data(), m * unit);
                stop = hits[i];
            }
        }
        buffer_.resize(size);
        const int64_t growth = int64_t(m) - n;
        size_t passed = 0;
        for (size_t row = 1; row < starts_.size(); ++row) {
            while (passed < hits.size() && hits[passed] < starts_[row]) ++passed;
            starts_[row] = static_cast<Pos>(starts_[row] + growth * int64_t(passed));
        }
        longestUnits_ = 0;
        for (Pos row = 0; row < rows(); ++row) longestUnits_ = std::max(longestUnits_, end(row) - start(row));
        lastLineEdit_ = {};
        ++textVersion_;
    } else {
        Buffer result(size);
        wchar_t* dest = result.data();
        Pos from = 0;
        auto copyHit = [&](Pos at) {
            append(dest, source.substr(from, at - from));
            append(dest, replacement);
            from = at + finder.size();
        };
        if (hits.empty()) {
            for (Pos p = finder.next(source, 0); p != absent; p = finder.next(source, p + finder.size())) copyHit(p);
        } else for (Pos at : hits) copyHit(at);
        append(dest, source.substr(from));
        install(std::move(result));
    }
    if (cost <= historyLimit) remember(std::move(revision)); else resetHistory();
    return count;
}

void Document::convertNewlines(Newline breaks) {
    if (breaks == newline) return;
    if (rows() > 1)
        install(converted(text(), breaks, rows() - 1, static_cast<Pos>((rows() - 1) * eol().size())));
    // Older revisions can still contain the previous newline sequence.
    resetHistory();
    newline = breaks;
}

}
