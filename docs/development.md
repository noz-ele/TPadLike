---
nav: 開発情報
order: 3
title: 開発情報
---
# ビルドとソース

## ビルド

| | |
| :--- | :--- |
| ビルド | `build.cmd` |
| テスト | `tests\run.cmd` |
| ビルドツール | Visual Studio Community 2022 17.11.4（MSVC 19.41.34120、x64） |

## ソースの構造

| ファイル | 内容 |
| :--- | :--- |
| `document.h` `document.cpp` | 文書の本体。テキストの保持、行の管理、読み込みと保存、文字コードの変換、検索、元に戻す履歴。画面には依存しない |
| `editor.cpp` | 編集領域。描画、折り返し、キャレットと選択、編集操作、色分け |
| `main.cpp` | ウィンドウ、メニュー、ダイアログ、コマンドの振り分け、設定の読み書き |
| `app.h` | アプリ全体の状態（`App`）とコマンドの一覧 |
| `ini.h` `ini.cpp` | INI ファイルの読み書き |
| `TPadLike.rc` `resource.h` | ダイアログ、アイコン、バージョン情報 |
| `TPadLike.manifest` | DPI 対応などの宣言 |
| `tests\` | テスト。内容は [tests/README.md](https://github.com/noz-ele/TPadLike/blob/main/tests/README.md) |
| `Profiles.ini` | 拡張子別プロファイルのサンプル |
| `Language_en.ini` | 英語の表示文字列。キーの一覧を兼ねる |

`main.cpp` と `editor.cpp` はどちらも `App` の実装で、`document.cpp` と `ini.cpp` を使います。`document.cpp` と `ini.cpp` は画面なしでテストできます。画面の文字列はソースに日本語で書いてあり、言語ファイルに同じキーがあれば置き換わります。
