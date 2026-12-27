---
title: Windows 用 Unicode テキストエディタ
home: true
---
<section class="hero">
<div>
<p class="platform">Windows 10 / 11　·　x64</p>
<h1>TPadLike</h1>
<p>行番号と桁ルーラーを見ながら、縦に並んだ文字をまとめて編集。TeraPad の操作感を参考にした、軽量な Unicode テキストエディタです。</p>
<a class="download" href="{{ site.repo }}/releases/latest">最新版をダウンロード ↓</a>
<p class="note">GitHub Releases で製品名の付いた ZIP を選んでください。</p>
</div>
<figure>
<img src="{{ '/assets/images/editor.png' | relative_url }}" width="801" height="292" alt="行番号と桁ルーラーを表示し、Python のコードを色分けした編集画面">
<figcaption>ダークブルーのテーマで Python ファイルを開いた例</figcaption>
</figure>
</section>

## 使い始めるには

1. ダウンロードした ZIP を、書き込み可能なフォルダーに展開します。
2. フォルダー内の `TPadLike.exe` を実行します。インストールは不要です。実行ファイルは未署名のため、初回に Windows の警告が表示されることがあります。
3. 編集画面にファイルをドロップすると、編集中の文書を残したまま、ファイルごとに別のウィンドウが開きます。

設定は実行ファイルと同じフォルダーの `TPadLike.ini` に保存されます。アンインストールするには、必要な文書や設定を退避してからフォルダーを削除してください。

## 編集に役立つ機能

- **矩形選択と貼り付け**　表や固定幅のデータから、特定の桁だけを選んで編集できます。
- **複数行の検索・置換**　改行は `\n`、タブは `\t` で指定できます。
- **文字コードの変換**　UTF-8（BOM あり・なし）、Shift_JIS（CP932）、UTF-16 LE に対応しています。
- **外部変更の通知**　ほかのアプリがファイルを書き換えるとタイトルバーに表示します。F5 で読み込み直せます。

[設定ファイル](settings.html)で拡張子別の色分けやタブ幅を変更できます。[更新履歴](changelog.html)と[ビルド方法](development.html)もご覧ください。

TPadLike は TeraPad の作者・公式とは無関係のソフトウェアです。
