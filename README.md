<p align="center">
  <img src="src/data/images/icon.svg" width="112" height="112" alt="Mozlumi icon">
</p>

# Mozlumi（もずるみ）

[日本語](#日本語) | [English](#english)

---

## 日本語

Mozlumi（もずるみ）は、[Mozkey](https://github.com/koyasi777/mozkey)（[google/mozc](https://github.com/google/mozc) をベースにした非公式フォーク）をさらにフォークした、macOS・Windows・Linux（Debian 13）用の非公式の日本語入力です。Curren Lumi Project（カレン ルミリア）が管理しています。Mozkey および Google とは関係ありません。

ダウンロードと使い方は、カレンラボの [Mozlumi（もずるみ）ダウンロード＆使い方](https://note.curren-lumi.blog/mozlumi-download/) にまとめています。

**最新版のダウンロード**: [Mac 版（PKG）](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_macos_universal.pkg) ／ [Windows 版（MSI）](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_windows_x64.msi) ／ [Linux 版（Debian 13、deb）](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_linux_amd64.deb)

> **外部との通信について**: 通信するのは、アップデートの確認とダウンロード（GitHub）のときだけです。AI変換を含め、変換はすべてパソコン（Mac・Windows・Linux）の中で行い、入力した文字や学習データを外部に送ることはありません。

### 公式の版と、ほかの方が配る版について
Mozlumi が配っているのは Mac 版・Windows 版・Linux 版（Debian 13 用の deb）で、こちらで対応しているのもこの3つです。ほかの方が Mozlumi を別の Linux などに組み込んで配っている場合があります。そうした版で起きた不具合は、その版を配っているところへお知らせください。

#### Mozlumi を組み込んで配る方へ
Mozlumi は 3-Clause BSD License です。組み込みや作り変えはできますが、LICENSE と THIRD_PARTY_NOTICES.md にある著作権の表示やライセンスの文は、配るものに必ず付けてください。
そのうえで、次のことをお願いします（ライセンスの条件ではなく、お願いです）。
- Mozlumi を使っていることを、名前とこのリポジトリへのリンクで示す
- Mozlumi の公式の版ではないことが分かるようにする
- その版で起きた不具合の問い合わせは、配っている方で受ける

### 主な機能

- **ローマ字の誤入力補正**: 隣のキーを押した、キーが入れ替わった、余分に押した・抜けた、長音を「oo」「ee」と打った、といった打ち間違いを推測して、直した候補を出します。Space で変換したときは、文全体を直した候補を「補正」「AI補正」の印付きで加えます。直した変換のほうがはっきり合うときは 1 番目に出し、元の変換は次の候補に残します（設定の「補正の強さ」を「控えめ」にすると、直した変換を 1 番目にはしません）
- **クセの学習**: 選んだ補正の打ち間違い方や、変換したあと確定する前に打ち直した直し方を覚え、次から出しやすくします
- **AI変換（カレン）**: Space で変換すると、パソコンの中で動く AI「カレン」（Curren v2 small）が同じ文を変換し、違う部分があれば「AI」の印付きで候補に加えます。Option+Tab（Windows・Linux は Ctrl+Tab）で、文全体を AI で変換し直せます
- **AI による補正の見直し**: 誤入力補正の候補を、AI が前の文の流れから見直し、合わないものを外したり、足したりします（「AI補正」の印）。前の文を返さないアプリでは、直前に確定した文を使います（メモリの中だけに置き、保存しません）
- **入力履歴からの文のサジェスト**: 確定した文（句読点で終わる文も）を覚えて、次に打ち始めたときに候補に出します
- **追加辞書**: アニメ・漫画・ゲーム、地元チェーン店、オーディオなど 11 種類の辞書から、使いたいものだけオンにできます（設定の「辞書」タブ。初期設定は全部オフ）。辞書はアプリに入っているので、通信はしません
- **候補の窓の位置**: 候補と予測の窓を、入力中の文字の下と上のどちらに優先して出すかと、文字とのすき間を選べます（設定の「入力外観」タブ。初期設定は下・すき間なし）

| 入力 | 補正候補の例 |
|---|---|
| `kqisya` | 会社、記者 |
| `denhsa` | 電車 |
| `kkaisya` | 会社 |
| `eega` | 映画 |
| `syooryuukenwoutu` | 昇竜拳を打つ |

誤入力補正は設定の「サジェスト」タブ、AI変換は「入力補助」タブでオン・オフできます（どちらも初期設定でオン）。

Mozkey との違い: ライブ変換と Zenz ライブ補正は使いません。句読点を打ったときの自動確定は、初期設定でオフです。Mozkey 本体の説明は [docs/README_mozkey.md](docs/README_mozkey.md) にあります。

### インストール

#### macOS

[最新版の PKG](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_macos_universal.pkg) をダウンロードして開いてください。版の番号が付いた `Mozlumi_v…_macos_universal.pkg` も [最新のリリース](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest) にあります（中身は同じです）。

- PKG は未署名です。初回は「システム設定」→「プライバシーとセキュリティ」から「このまま開く」で開いてください
- 初めてインストールしたときだけ、最後にログアウトが必要です
- Mozkey とは別のアプリとして入るので、並べて使えます。学習データ・設定も別です（`~/Library/Application Support/Mozlumi`）
- 動作を確認しているのは Apple Silicon の Mac です

#### Windows

[最新版の MSI](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_windows_x64.msi) をダウンロードして開いてください。版の番号が付いた `Mozlumi_v…_windows_x64.msi` も [最新のリリース](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest) にあります（中身は同じです）。

- MSI は未署名です。「Windows によって PC が保護されました」と出たら、「詳細情報」→「実行」で開いてください
- インストールの途中で、管理者の確認（ユーザーアカウント制御）が出ます
- Mozkey とは別のアプリとして入ります。学習データ・設定も別です（`%USERPROFILE%\AppData\LocalLow\Mozlumi`）
- x64 版だけです。動作を確認しているのは Windows 11（x64）です
- AI変換には、AVX2・FMA・F16C・BMI2・SSE4.2 に対応した CPU が必要です。対応していない PC では AI を使わずに変換し、設定に「この PC の CPU では AI を使えません」と出ます

#### Linux（Debian 13）

[最新版の deb](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_linux_amd64.deb) をダウンロードして、保存したフォルダで次を実行してください。版の番号が付いた `Mozlumi_v…_linux_amd64.deb` も [最新のリリース](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest) にあります（中身は同じです）。

```bash
sudo apt install ./Mozlumi_linux_amd64.deb
```

- 入れたあと、ログアウトして入り直してください。そのあと、GNOME の設定の「キーボード」で、入力ソースに日本語の「Mozlumi:あ」を追加します
- 対象は Debian 13（amd64）の IBus です。動作を確認しているのは GNOME（Wayland）です。Ubuntu 26.04 LTS でも、入れて変換できることを確認しています。Ubuntu 24.04 LTS には、必要な部品（Qt）が古いため入りません。そのほかの Linux では確認していません
- Debian の Mozc とは別に入ります。設定と学習データは `~/.config/mozlumi` にあり、アンインストールしても残ります
- AI変換には、AVX2・FMA・F16C・BMI2・SSE4.2 に対応した CPU が必要です。対応していない PC では AI を使わずに変換し、設定に「この PC の CPU では AI を使えません」と出ます

### アップデート

1 日 1 回 GitHub を確認し、新しい版があれば知らせます。毎日の確認は、設定の「プライバシー」タブで止められます。

- **macOS**: 入力メニューの「アップデートを確認...」からも確認できます。更新は管理者のパスワードを入れるだけで、ログアウトは不要です
- **Windows**: 入力モードのメニューの「アップデートを確認」からも確認できます。更新するときは管理者の確認（ユーザーアカウント制御）が出ます。**更新したあとに、Windows を再起動してください**。再起動するまで、開いたままのアプリで候補の窓やバッジが出ないことがあります
- **Linux**: 入力メニューの「ツール」→「アップデートを確認」からも確認できます。更新するときはパスワードを求められ、終わると IBus を再起動します

### ビルド（macOS）

必要なもの（Xcode、Bazelisk など）は [docs/build_mozc_in_osx.md](docs/build_mozc_in_osx.md) を参照してください。

```bash
cd src
bazelisk build --config=oss_macos --config=release_build \
  --macos_cpus=x86_64,arm64 --define=MOZKEY_INSTALLABLE=1 //mac:package
```

成果物: `src/bazel-bin/mac/Mozc.pkg`

### ビルド（Windows）

必要なもの（Visual Studio 2022、Python、Bazelisk など）は [docs/build_mozc_in_windows.md](docs/build_mozc_in_windows.md) を参照してください。リポジトリの一番上で辞書を用意してから、`src` でビルドします。

```powershell
.\tools\dictionary\prepare_daily_dictionary.ps1
cd src
python build_tools/update_deps.py
python build_tools/build_qt.py --release --confirm_license
bazelisk build --config release_build package
```

成果物: `src\bazel-bin\win32\installer\Mozlumi64.msi`

GitHub Actions の「Mozlumi Windows build (manual)」でもビルドできます（手動で動かしたときだけ動きます）。

### ビルド（Linux）

Debian 13 のコンテナで deb を作り、別のコンテナで確かめます。手順は [tools/linux/README.md](tools/linux/README.md) を参照してください。

### ライセンス・クレジット

Mozc・Mozkey と同じく 3-Clause BSD License です（サードパーティのコードを除く）。詳しくは [LICENSE](LICENSE)、[AUTHORS](AUTHORS)、[CONTRIBUTORS](CONTRIBUTORS)、[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) を参照してください。

- [Mozc](https://github.com/google/mozc) — Google
- [Mozkey](https://github.com/koyasi777/mozkey) — koyasi777
- AI のモデル [Curren v2 small](https://huggingface.co/Curren-Lumi-Project/curren-v2-small-gguf) — Miwa-Keita の [zenz-v3.2-small](https://huggingface.co/Miwa-Keita/zenz-v3.2-small) を Curren Lumi Project が再学習（CC BY-SA 4.0）
- [追加辞書](src/data/dictionary_packs/LICENSE.md) — 日本語版ウィキペディアと Wikidata の情報をもとに Curren Lumi Project が選んで作成（CC BY-SA 4.0）

---

## English

Mozlumi is an unofficial Japanese input method for macOS, Windows and Linux (Debian 13), forked from [Mozkey](https://github.com/koyasi777/mozkey), which is itself an unofficial fork of [google/mozc](https://github.com/google/mozc). It is maintained by Curren Lumi Project (Curren Lumilia) and is not affiliated with Mozkey or Google.

Download and usage guide (in Japanese): [Mozlumi on カレンラボ](https://note.curren-lumi.blog/mozlumi-download/)

**Download the latest version**: [Mac (PKG)](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_macos_universal.pkg) / [Windows (MSI)](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_windows_x64.msi) / [Linux (Debian 13, deb)](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_linux_amd64.deb)

> **Network access**: Mozlumi uses the network only to check for and download updates (GitHub). All conversion, including AI conversion, runs on your computer (Mac, Windows or Linux); what you type and the learning data are never sent anywhere.

### Official versions and versions distributed by others
Mozlumi is distributed for Mac, Windows and Linux (a deb for Debian 13), and these are the only versions supported here. Others may bundle Mozlumi into other Linux systems and distribute it. If you run into a problem with such a version, please report it to whoever distributes that version.

#### For those who bundle and distribute Mozlumi
Mozlumi is licensed under the 3-Clause BSD License. You may bundle and modify it, but you must include the copyright notices and license texts in LICENSE and THIRD_PARTY_NOTICES.md with anything you distribute.
We also ask the following (these are requests, not license conditions):
- Show that you use Mozlumi, with its name and a link to this repository
- Make it clear that your version is not an official Mozlumi release
- Handle bug reports for your version yourself

### Features

- **Romaji typing correction**: guesses typos such as a neighboring key, swapped keys, an extra or missed key, and long vowels typed as "oo" or "ee", and offers corrected candidates. On Space conversion, whole-sentence fixes are added, marked 「補正」 or 「AI補正」. A fix comes first when it clearly fits better, and the original conversion stays as the next candidate (with 「補正の強さ」 set to 「控えめ」 in the settings, fixes never come first)
- **Learning your habits**: the kinds of typos you pick corrections for, and fixes you make by retyping after converting and before committing, are learned and offered more readily next time
- **AI conversion (Curren)**: on Space conversion, Curren (Curren v2 small), an AI running on your computer, converts the same text and, where it differs, adds its result marked "AI". Option+Tab (Ctrl+Tab on Windows and Linux) reconverts the whole sentence with the AI
- **AI review of corrections**: the AI reviews typing corrections with the preceding text, removing those that do not fit and adding others (marked 「AI補正」). In apps that do not provide the preceding text, the text committed just before is used (kept only in memory, never saved)
- **Sentence suggestions from input history**: committed sentences (including those ending with punctuation) are offered when you start typing them again
- **Additional dictionaries**: 11 optional dictionaries, such as anime, manga and games, local chains, and audio. Turn on only the ones you want (「辞書」 tab of the settings; all off by default). They are built into the app and work offline
- **Position of the candidate window**: choose whether the candidate and suggestion windows prefer below or above the text you are typing, and the gap from the text (「入力外観」 tab of the settings; below with no gap by default)

| Input | Example correction |
|---|---|
| `kqisya` | 会社、記者 |
| `denhsa` | 電車 |
| `kkaisya` | 会社 |
| `eega` | 映画 |
| `syooryuukenwoutu` | 昇竜拳を打つ |

Typing correction is on the Suggest tab of the settings, and AI conversion on the Advanced tab (「入力補助」). Both are on by default.

Differences from Mozkey: live conversion and Zenz live correction are not used, and committing on punctuation is off by default. For Mozkey itself, see [docs/README_mozkey.md](docs/README_mozkey.md).

### Installation

#### macOS

Download [the latest PKG](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_macos_universal.pkg) and open it. The numbered `Mozlumi_v…_macos_universal.pkg` is also in [the latest release](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest) (the same file).

- The PKG is not signed. The first time, open it with "Open Anyway" in System Settings → Privacy & Security
- Only a first installation asks you to log out at the end
- Mozlumi is installed as a separate app from Mozkey, so both can be used. Learning data and settings are separate too (`~/Library/Application Support/Mozlumi`)
- Tested on Apple Silicon Macs

#### Windows

Download [the latest MSI](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_windows_x64.msi) and open it. The numbered `Mozlumi_v…_windows_x64.msi` is also in [the latest release](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest) (the same file).

- The MSI is not signed. If "Windows protected your PC" appears, choose "More info" → "Run anyway"
- The installation asks for administrator approval (User Account Control)
- Mozlumi is installed as a separate app from Mozkey. Learning data and settings are separate too (`%USERPROFILE%\AppData\LocalLow\Mozlumi`)
- x64 only. Tested on Windows 11 (x64)
- AI conversion needs a CPU with AVX2, FMA, F16C, BMI2 and SSE4.2. On other PCs, Mozlumi converts without the AI, and the settings say 「この PC の CPU では AI を使えません」

#### Linux (Debian 13)

Download [the latest deb](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest/download/Mozlumi_linux_amd64.deb) and run this in the folder where you saved it. The numbered `Mozlumi_v…_linux_amd64.deb` is also in [the latest release](https://github.com/Curren-Lumi-Project/mozlumi/releases/latest) (the same file).

```bash
sudo apt install ./Mozlumi_linux_amd64.deb
```

- Log out and log in again after installing. Then add the Japanese input source 「Mozlumi:あ」 in Keyboard in the GNOME settings
- For IBus on Debian 13 (amd64). Tested on GNOME (Wayland). Installing and converting were also checked on Ubuntu 26.04 LTS. It cannot be installed on Ubuntu 24.04 LTS, because its Qt is too old. Other Linux systems are not tested
- Installed separately from Debian's Mozc. Settings and learning data are in `~/.config/mozlumi` and remain after uninstalling
- AI conversion needs a CPU with AVX2, FMA, F16C, BMI2 and SSE4.2. On other PCs, Mozlumi converts without the AI, and the settings say 「この PC の CPU では AI を使えません」

### Updates

Mozlumi checks GitHub once a day and lets you know when a new version is available. The daily check can be turned off on the Privacy tab of the settings.

- **macOS**: you can also check from "Check for Updates..." in the input menu. Updating only needs an administrator password, with no logout
- **Windows**: you can also check from "Check for Updates" in the input mode menu. Updating asks for administrator approval (User Account Control). **Restart Windows after updating**. Until then, the candidate window and the badge may not appear in apps that were already open
- **Linux**: you can also check from 「ツール」 → 「アップデートを確認」 in the input menu. Updating asks for your password, and IBus restarts at the end

### Build (macOS)

For requirements (Xcode, Bazelisk, and so on), see [docs/build_mozc_in_osx.md](docs/build_mozc_in_osx.md).

```bash
cd src
bazelisk build --config=oss_macos --config=release_build \
  --macos_cpus=x86_64,arm64 --define=MOZKEY_INSTALLABLE=1 //mac:package
```

Output: `src/bazel-bin/mac/Mozc.pkg`

### Build (Windows)

For requirements (Visual Studio 2022, Python, Bazelisk, and so on), see [docs/build_mozc_in_windows.md](docs/build_mozc_in_windows.md). Prepare the dictionary at the top of the repository, then build in `src`.

```powershell
.\tools\dictionary\prepare_daily_dictionary.ps1
cd src
python build_tools/update_deps.py
python build_tools/build_qt.py --release --confirm_license
bazelisk build --config release_build package
```

Output: `src\bazel-bin\win32\installer\Mozlumi64.msi`

The GitHub Actions workflow "Mozlumi Windows build (manual)" builds it too (it runs only when started by hand).

### Build (Linux)

The deb is built in a Debian 13 container and checked in another one. See [tools/linux/README.md](tools/linux/README.md) (in Japanese).

### License and credits

3-Clause BSD License, like Mozc and Mozkey (except third-party code). See [LICENSE](LICENSE), [AUTHORS](AUTHORS), [CONTRIBUTORS](CONTRIBUTORS) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

- [Mozc](https://github.com/google/mozc) — Google
- [Mozkey](https://github.com/koyasi777/mozkey) — koyasi777
- AI model [Curren v2 small](https://huggingface.co/Curren-Lumi-Project/curren-v2-small-gguf) — fine-tuned by Curren Lumi Project from Miwa-Keita’s [zenz-v3.2-small](https://huggingface.co/Miwa-Keita/zenz-v3.2-small) (CC BY-SA 4.0)
- [Additional dictionaries](src/data/dictionary_packs/LICENSE.md) — selected by Curren Lumi Project based on information from Japanese Wikipedia and Wikidata (CC BY-SA 4.0)
