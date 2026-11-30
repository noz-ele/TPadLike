// TPadLike テスト共通ヘッダ: 合否集計・一時フォルダ・ファイル読み書きヘルパ。
// 製品コードには依存しない(windows.h と標準ライブラリのみ)。
#pragma once

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace testing {

// ---------------------------------------------------------------------------------------------
// 合否集計
//   CHECK(cond)          合格必須。偽なら失敗に数える。
//   KNOWN(cond, "説明")  既知不具合。cond は「あるべき挙動」。偽なら KNOWN-ISSUE、真なら FIXED。どちらも失敗ではない。
//   SKIP("説明")         環境の都合で判定できなかった項目。

inline int checks = 0, failures = 0, knowns = 0, fixeds = 0, skips = 0;

inline bool check(bool ok, const char* expression, const char* file, int line) {
    ++checks;
    if (!ok) {
        ++failures;
        const char* name = file;
        for (const char* p = file; *p; ++p) if (*p == '\\' || *p == '/') name = p + 1;
        std::printf("  FAIL %s:%d: %s\n", name, line, expression);
        std::fflush(stdout);
    }
    return ok;
}

inline void known(bool shouldHold, const char* description) {
    if (shouldHold) {
        ++fixeds;
        std::printf("  FIXED: %s — 合格必須へ昇格してください\n", description);
    } else {
        ++knowns;
        std::printf("  KNOWN-ISSUE: %s\n", description);
    }
    std::fflush(stdout);
}

inline void skip(const char* description) {
    ++skips;
    std::printf("  SKIP: %s\n", description);
    std::fflush(stdout);
}

inline void section(const char* name) {
    std::printf("[%s]\n", name);
    std::fflush(stdout);
}

template<class... Args>
inline void info(const char* format, Args... args) {
    std::printf("  ");
    std::printf(format, args...);
    std::printf("\n");
    std::fflush(stdout);
}

// 集計行を表示して終了コード(合格必須の失敗が 1 つでもあれば 1)を返す。
inline int summary(const char* program) {
    std::printf("\n%s: CHECK %d / 失敗 %d / KNOWN %d / FIXED %d / SKIP %d\n", program, checks, failures, knowns, fixeds, skips);
    std::printf("%s: %s\n", program, failures ? "FAILED" : "PASSED");
    std::fflush(stdout);
    return failures ? 1 : 0;
}

#define CHECK(cond) ::testing::check(static_cast<bool>(cond), #cond, __FILE__, __LINE__)
#define KNOWN(cond, description) ::testing::known(static_cast<bool>(cond), description)
#define SKIP(description) ::testing::skip(description)

// コンソールへ UTF-8 で出す(パイプ先でもバイト列は UTF-8 のまま)。
inline void initConsole() {
    SetConsoleOutputCP(CP_UTF8);
    std::setvbuf(stdout, nullptr, _IOFBF, 1 << 16);
    // クラッシュ時に WER のダイアログでユーザーの画面が止まらないようにする。
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
}

// 引数 n 番目を整数で読む(無ければ既定値)。
inline unsigned long argOr(int argc, wchar_t** argv, int index, unsigned long fallback) {
    return argc > index ? std::wcstoul(argv[index], nullptr, 10) : fallback;
}

// ---------------------------------------------------------------------------------------------
// 一時フォルダ: %TEMP%\tpadlike-tests-<tag>-<pid> を作り、破棄時に中身ごと消す。
// 読み取り専用・隠し・システム属性のファイルも属性を外してから消す。

inline bool removeTree(const std::wstring& path) {
    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileW((path + L"\\*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = data.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::wstring child = path + L"\\" + name;
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                removeTree(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(path.c_str()) != 0;
}

class TempDir {
public:
    explicit TempDir(const wchar_t* tag) {
        wchar_t base[MAX_PATH + 1]{};
        GetTempPathW(MAX_PATH, base);
        path_ = std::wstring(base) + L"tpadlike-tests-" + tag + L"-" + std::to_wstring(GetCurrentProcessId());
        removeTree(path_);
        ok_ = CreateDirectoryW(path_.c_str(), nullptr) != 0;
    }
    ~TempDir() { cleanup(); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    bool ok() const { return ok_; }
    const std::wstring& path() const { return path_; }
    std::wstring operator()(const wchar_t* name) const { return path_ + L"\\" + name; }
    // 後始末。消えたことを確認して表示する。
    bool cleanup() {
        if (path_.empty()) return true;
        removeTree(path_);
        const bool gone = GetFileAttributesW(path_.c_str()) == INVALID_FILE_ATTRIBUTES;
        if (!gone) std::printf("  WARNING: 一時フォルダを削除できませんでした: %ls\n", path_.c_str());
        path_.clear();
        return gone;
    }

private:
    std::wstring path_;
    bool ok_ = false;
};

// ---------------------------------------------------------------------------------------------
// ファイル読み書き

inline bool writeBytes(const std::wstring& path, const std::string& bytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    for (size_t at = 0; at < bytes.size() && ok;) {
        const DWORD part = static_cast<DWORD>(std::min<size_t>(bytes.size() - at, size_t(1) << 26));
        DWORD n = 0;
        ok = WriteFile(h, bytes.data() + at, part, &n, nullptr) && n == part;
        at += part;
    }
    return CloseHandle(h) && ok;
}

inline bool readBytes(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size)) { CloseHandle(h); return false; }
    out.resize(static_cast<size_t>(size.QuadPart));
    size_t at = 0;
    DWORD n = 0;
    while (at < out.size() &&
        ReadFile(h, out.data() + at, static_cast<DWORD>(std::min<size_t>(out.size() - at, size_t(1) << 26)), &n, nullptr) && n)
        at += n;
    CloseHandle(h);
    return at == out.size();
}

inline std::string readOr(const std::wstring& path) {
    std::string out;
    if (!readBytes(path, out)) return "<unreadable>";
    return out;
}

inline long long fileSize(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return -1;
    return (static_cast<long long>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

// フォルダ内の保存用一時ファイル(.tpadlike-*.tmp)の数。
inline int countTemps(const std::wstring& dir) {
    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileW((dir + L"\\.tpadlike-*.tmp").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do ++n; while (FindNextFileW(find, &data));
    FindClose(find);
    return n;
}

inline std::string utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

}  // namespace testing
