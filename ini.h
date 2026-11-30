#pragma once

#include "document.h"

namespace pad {

// A settings file. Any encoding Document can detect is read; it is always written as UTF-8 without BOM.
// Holds a cross-process lock while alive, so that windows sharing the file do not lose each other's changes.
class Ini {
public:
    using Entry = std::pair<std::wstring, std::wstring>;

    enum class Mode { Settings, Utf8ReadOnly };

    explicit Ini(const std::wstring& path, Mode mode = Mode::Settings);
    ~Ini();
    Ini(const Ini&) = delete;
    Ini& operator=(const Ini&) = delete;

    std::wstring text(View group, View key, View fallback = {}) const;
    std::vector<Entry> entries(View group) const;
    UINT number(View group, View key, UINT fallback) const;
    void set(View group, View key, View value);
    // Replaces every key of the group; comments stay.
    void replace(View group, const std::vector<Entry>& entries);
    // Fails without touching the file when the existing file could not be read.
    bool save();

private:
    size_t header(View group) const;
    size_t groupEnd(size_t header) const;
    size_t ensureGroup(View group);

    std::wstring path_;
    Document doc_;
    std::vector<std::wstring> lines_;
    HANDLE mutex_ = nullptr;
    bool locked_ = false, readable_ = false;
};

}
