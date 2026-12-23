# Mozlumi の Debian 13 向け試作

対象は amd64、GNOME / Wayland、IBus です。通常変換とローマ字の打ち間違い補正を試せます。AVX2・FMA・F16C・BMI2・SSE4.2 の揃った CPU でローカル AI を使えます。色付きバッジは Qt の候補画面に表示されます。

## 作成と自動確認

`feat/v1.4.0` への push で [専用の Actions](../../.github/workflows/mozlumi-linux-debian13.yml) が起動します。辞書は他のデスクトップ版と同じ固定入力から生成し、[3ファイルのハッシュ](daily.sha256) が一致した場合だけ進めます。入力の取得に失敗した場合も別の版には切り替えません。

ビルド用と確認用に別々の Debian 13 コンテナを使います。確認用では apt での導入、IBus のエンジン一覧、実際の変換サーバーの候補と確定、Debian 版 Mozc との同居、削除時のプロファイル保持を確認します。仮想画面での登録とサーバーの確認だけでは、実機での入力や候補の位置は確認できません。

成功時には .deb と .deb.sha256 を同じ Artifact に7日間保存します。タグやリリースは作りません。ビルドと検証のスクリプトは使い捨てコンテナ専用です。実機では実行しないでください。

## ThinkPad での確認

1. Artifact を展開し、同じディレクトリで次の2行を順に実行します。最初の行で OK が出た場合だけインストールします。

   ```sh
   sha256sum -c Mozlumi_v1.4.0_build124_linux_amd64.deb.sha256
   sudo apt install ./Mozlumi_v1.4.0_build124_linux_amd64.deb
   ```

2. ログインし直し、`ibus list-engine | grep mozlumi` で3つの名前を確認します。GNOME のキーボード設定で、日本語の入力ソースに「Mozlumi:あ」（`mozlumi-on`）を追加します。「Mozlumi」は通常の切り替え用、「Mozlumi:A_」は直接入力から始める項目です。
3. テキストエディタで `nihongo` と `denhsa` を別々に入力して Space を押し、それぞれ「日本語」と「電車」が候補にあるか、Enter で確定できるかを確認します。候補の位置と設定画面も確認してください。
4. Qt の候補表示は XWayland を使います。Wayland で DISPLAY がない場合には IBus 標準の候補表示になります。GNOME 上で Qt の候補位置がずれる場合は、`$XDG_CONFIG_HOME/mozlumi/ibus_config.textproto`（未設定時は `~/.config/mozlumi/ibus_config.textproto`）の `mozc_renderer` 内で `enabled : False` にし、再ログインすると IBus 標準の候補表示を試せます。このフィールド名は既存の設定形式に合わせています。
5. 削除する場合は別の入力ソースに切り替えて Mozlumi を入力ソースから外し、`sudo apt remove ibus-mozlumi` を実行します。個人の設定、学習データ、ユーザー辞書は残ります。

## 更新

ログイン後、ユーザータイマーが1時間ごとに起動します。自動確認を有効にすると、前回の確認に成功してから24時間後に GitHub の最新リリースを確認します。自動確認は設定画面で停止できます。手動確認は IBus の「ツール」→「アップデートを確認」です。変換はローカルで実行します。通信に失敗した場合は次のタイマー起動時に再試行します。通知の返事を待っている間も手動で確認できます。

更新前に未確定の入力を確定してください。更新ツールは完了画面を閉じると、そのユーザーの IBus を再起動します。手動インストール時や、ほかのユーザーのセッションでは、ログアウトして入り直してください。
