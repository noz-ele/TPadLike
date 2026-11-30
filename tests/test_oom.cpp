// TPadLike Document 層のメモリ不足テスト。ジョブオブジェクトでこのプロセスのコミット上限を 450MB にする。
// ジョブの上限は解除できないため、必ず独立したプロセスとして実行する(ASan なし /O2 でビルド)。
// 使い方: test_oom.exe [limitMB=N]   既定 450
#include "document.h"
#include "testing.h"

#include <stdexcept>
#include <string>
#include <vector>

using namespace pad;
using namespace testing;

namespace {

bool indexConsistent(const Document& doc) {
    const View text = doc.text();
    Pos row = 0;
    if (doc.start(0) != 0) return false;
    for (size_t p = 0; p < text.size(); ++p) {
        if (text[p] == L'\r' || text[p] == L'\n') {
            const size_t at = p;
            if (text[p] == L'\r' && p + 1 < text.size() && text[p + 1] == L'\n') ++p;
            if (doc.end(row) != at) return false;
            ++row;
            if (row >= doc.rows() || doc.start(row) != p + 1) return false;
        }
    }
    return row + 1 == doc.rows() && doc.end(row) == text.size();
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    initConsole();
    unsigned limitMB = 450;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg.rfind(L"limitMB=", 0) == 0) limitMB = std::wcstoul(arg.c_str() + 8, nullptr, 10);
        else { std::printf("unknown argument: %ls\n", arg.c_str()); return 2; }
    }
    std::printf("test_oom: limitMB=%u\n", limitMB);
    section("E. メモリ不足");
    TempDir scratch(L"oom");
    if (!CHECK(scratch.ok())) return summary("test_oom");
    const auto large = scratch(L"large300.txt");
    const auto output = scratch(L"oom_save.txt");
    {
        std::string file(300u * 1024 * 1024, 'x');
        for (size_t p = 99; p < file.size(); p += 100) file[p] = '\n';
        CHECK(writeBytes(large, file));
    }

    // LF 区切り 5,000 万文字の文書 + Undo 可能な小編集 1 つ。
    Document doc;
    doc.newline = Newline::Lf;
    {
        std::wstring text(50u * 1000 * 1000, L'a');
        for (size_t p = 99; p < text.size(); p += 100) text[p] = L'\n';
        std::vector<Edit> edits;
        edits.push_back({0, 0, std::move(text)});
        doc.edit(std::move(edits), 0, 0);
    }
    {
        std::vector<Edit> small;
        small.push_back({0, 1, L"b"});
        doc.edit(std::move(small), 0, 1);
    }
    const Pos length = doc.length(), rows = doc.rows();
    const auto intact = [&] {
        return doc.length() == length && doc.rows() == rows && doc.text()[0] == L'b' && doc.text()[length - 1] == L'\n' &&
            doc.canUndo() && indexConsistent(doc);
    };
    CHECK(length == 50u * 1000 * 1000 && rows == 500001);
    CHECK(intact());

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.ProcessMemoryLimit = static_cast<SIZE_T>(limitMB) * 1024 * 1024;
    const bool capped = job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
        AssignProcessToJobObject(job, GetCurrentProcess());
    if (!capped) {
        SKIP("ジョブオブジェクトでコミット上限を設定できない環境のため、メモリ不足テストを実行しない");
    } else {
        info("コミット上限 %u MB を設定(文書 %u 単位 = %u MB)", limitMB, length, static_cast<unsigned>(size_t(length) * 2 / 1024 / 1024));
        // 例外 (bad_alloc / length_error) か false で終わり、文書が元のままであること。
        const auto attempt = [&](const char* what, auto&& action) {
            const char* outcome = "完了(想定外)";
            bool refused = false;
            try {
                refused = !action();
                if (refused) outcome = "false";
            } catch (const std::bad_alloc&) {
                outcome = "bad_alloc"; refused = true;
            } catch (const std::length_error&) {
                outcome = "length_error"; refused = true;
            } catch (const std::exception& e) {
                outcome = e.what();
            }
            const bool ok = intact();
            info("%-40s -> %s, 文書無傷=%d", what, outcome, ok);
            CHECK(refused);
            CHECK(ok);
        };
        attempt("全置換 a→aaaaaaaa (100MB→800MB)", [&] { doc.replaceAll(Finder(L"a", true), L"aaaaaaaa", 0); return true; });
        attempt("300MB ファイルの読み込み", [&] { return doc.load(large.c_str(), Encoding::Auto); });
        attempt("9,000 万文字の単一挿入", [&] {
            std::vector<Edit> edits;
            edits.push_back({10, 0, std::wstring(90u * 1000 * 1000, L'z')});
            doc.edit(std::move(edits), 0, 0);
            return true;
        });
        attempt("40 万行に 200 文字ずつの複数編集", [&] {
            std::vector<Edit> edits;
            for (Pos row = 0; row < 400000; ++row) edits.push_back({doc.start(row), 0, std::wstring(200, L' ')});
            doc.edit(std::move(edits), 0, 0);
            return true;
        });
        // 上限下でも CRLF 変換付きのチャンク保存は成功し、サイズが正しい。
        bool saved = false;
        try {
            saved = doc.save(output.c_str(), Encoding::Utf8, Newline::CrLf);
        } catch (const std::exception& e) {
            info("保存で例外: %s", e.what());
        }
        CHECK(saved);
        CHECK(fileSize(output) == static_cast<long long>(length) + (rows - 1));
        CHECK(intact());
        info("上限下の CRLF 変換保存: 成功=%d サイズ=%lld", saved, fileSize(output));
        // その後も Undo が効く。
        bool undone = false;
        try {
            doc.undo();
            undone = doc.text()[0] == L'a' && doc.length() == length && indexConsistent(doc);
        } catch (const std::exception& e) {
            info("Undo で例外: %s", e.what());
        }
        CHECK(undone);
    }
    DeleteFileW(large.c_str());
    DeleteFileW(output.c_str());
    CHECK(GetFileAttributesW(large.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(scratch.cleanup());
    return summary("test_oom");
}
