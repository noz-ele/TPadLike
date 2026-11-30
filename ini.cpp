#include "ini.h"

#include <algorithm>
#include <cwchar>

namespace pad {
namespace {

View trim(View text) {
    const auto first = text.find_first_not_of(L" \t");
    if (first == View::npos) return {};
    return text.substr(first, text.find_last_not_of(L" \t") - first + 1);
}

bool same(View a, View b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool isHeader(View line) {
    line = trim(line);
    return !line.empty() && line.front() == L'[';
}

bool isComment(View line) {
    line = trim(line);
    return !line.empty() && line.front() == L';';
}

// The key of a "key=value" line, or empty.
View keyOf(View line) {
    const auto equal = line.find(L'=');
    return equal == View::npos || isComment(line) ? View{} : trim(line.substr(0, equal));
}

View valueOf(View line) {
    View value = trim(line.substr(line.find(L'=') + 1));
    if (value.size() >= 2 && (value.front() == L'"' || value.front() == L'\'') && value.back() == value.front())
        value = value.substr(1, value.size() - 2);
    return value;
}

std::wstring entry(View key, View value) { return std::wstring(key).append(L"=").append(value); }

}

Ini::Ini(const std::wstring& path, Mode mode) : path_(path) {
    const bool settings = mode == Mode::Settings;
    if (settings) {
        mutex_ = CreateMutexW(nullptr, FALSE, L"Local\\TPadLike.Settings");
        if (mutex_) {
            const DWORD wait = WaitForSingleObject(mutex_, 2000);
            locked_ = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
        }
    }
    Failure failure;
    readable_ = doc_.load(path_.c_str(), settings ? Encoding::Auto : Encoding::Utf8, false, &failure) ||
        (settings && failure.reason == Reason::Open && failure.code == ERROR_FILE_NOT_FOUND);
    if (!readable_ || (!settings && doc_.text().find(L'\0') != View::npos)) return;
    for (Pos row = 0; row < doc_.rows(); ++row) lines_.emplace_back(doc_.line(row));
}

Ini::~Ini() {
    if (locked_) ReleaseMutex(mutex_);
    if (mutex_) CloseHandle(mutex_);
}

size_t Ini::header(View group) const {
    for (size_t i = 0; i < lines_.size(); ++i) {
        if (!isHeader(lines_[i])) continue;
        const View line = trim(lines_[i]);
        const auto close = line.find(L']');
        if (close != View::npos && same(trim(line.substr(1, close - 1)), group)) return i;
    }
    return lines_.size();
}

size_t Ini::groupEnd(size_t at) const {
    size_t end = at + 1;
    while (end < lines_.size() && !isHeader(lines_[end])) ++end;
    while (end > at + 1 && trim(lines_[end - 1]).empty()) --end;
    return end;
}

size_t Ini::ensureGroup(View group) {
    const size_t at = header(group);
    if (at < lines_.size()) return at;
    if (!lines_.empty() && trim(lines_.back()).empty()) lines_.pop_back();
    lines_.push_back(L"[" + std::wstring(group) + L"]");
    lines_.emplace_back();
    return lines_.size() - 2;
}

std::wstring Ini::text(View group, View key, View fallback) const {
    const size_t at = header(group);
    if (at < lines_.size())
        for (size_t i = at + 1, end = groupEnd(at); i < end; ++i)
            if (same(keyOf(lines_[i]), key)) return std::wstring(valueOf(lines_[i]));
    return std::wstring(fallback);
}

std::vector<Ini::Entry> Ini::entries(View group) const {
    std::vector<Entry> entries;
    const size_t at = header(group);
    if (at < lines_.size()) {
        for (size_t i = at + 1, end = groupEnd(at); i < end; ++i) {
            const View key = keyOf(lines_[i]);
            if (!key.empty()) entries.emplace_back(key, valueOf(lines_[i]));
        }
    }
    return entries;
}

UINT Ini::number(View group, View key, UINT fallback) const {
    const auto value = text(group, key);
    return value.empty() ? fallback : static_cast<UINT>(std::wcstol(value.c_str(), nullptr, 10));
}

void Ini::set(View group, View key, View value) {
    const size_t at = ensureGroup(group), end = groupEnd(at);
    for (size_t i = at + 1; i < end; ++i) {
        if (!same(keyOf(lines_[i]), key)) continue;
        lines_[i] = entry(key, value);
        return;
    }
    lines_.insert(lines_.begin() + end, entry(key, value));
}

void Ini::replace(View group, const std::vector<Entry>& entries) {
    const size_t at = ensureGroup(group);
    const auto first = lines_.begin() + at + 1, last = lines_.begin() + groupEnd(at);
    lines_.erase(std::remove_if(first, last, [](const std::wstring& line) { return !keyOf(line).empty(); }), last);
    for (const auto& [key, value] : entries) lines_.insert(lines_.begin() + groupEnd(at), entry(key, value));
}

bool Ini::save() {
    if (!locked_ || !readable_) return false;
    std::wstring joined;
    for (size_t i = 0; i < lines_.size(); ++i) {
        if (i) joined += doc_.eol();
        joined += lines_[i];
    }
    doc_.edit({{0, doc_.length(), std::move(joined)}}, 0, 0);
    if (!doc_.dirty() && doc_.encoding == Encoding::Utf8) return true;
    if (!doc_.save(path_.c_str(), Encoding::Utf8, doc_.newline)) return false;
    doc_.encoding = Encoding::Utf8;
    return true;
}

}
