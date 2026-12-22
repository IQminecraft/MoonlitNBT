# MoonlitNBT — 技術者向けメモ

利用者向けの説明は [README.md](README.md) を参照してください。ここには内部仕様と解析への入口だけを置きます。

## 解析まとめサイト

Minecraft Bedrock の静的解析結果（edition / version / theme 別）はこちらに集約しています。

- **mc-analysis**: https://mc-analysis.topaz-gymnast-5d1.workers.dev

テーマページ（MoonlitNBT クライアント、ブロックエンティティ、エンティティ、レジストリ、NBT、旧バージョンなど）に、見つけ方・構造・特徴をまとめています。調査結果はまず docs として投入し、分類して本体テーマページへ完全統合できたら docs から削除する運用です。

## 概要

- Windows 11 向け注入型 DLL フッククライアント。アドオンでも LeviLamina 基盤でもありません
- ゲーム自身の UI レンダラに描画します（独自 D3D / ImGui オーバーレイは使っていません。そのため角丸の本物の AA 曲線は現行描画経路では出せません）
- バージョン文字列の唯一の定義は `src/client/version.hpp` の `mc::kClientVersion`。ウォーターマークとログの起動行もこの値を使います

## 対応プロファイル

exe からバージョンを自動検出し、内部のプロファイル表（シグネチャ・オフセット）を切り替えます。

| Edition | Version | 備考 |
|---|---|---|
| 通常 | 1.26.71.01 | 主対象 |
| 通常 | 1.26.70.03 | |
| Preview | 1.27.0.22 | 今回追加分は実機未確認 |
| Education | 1.26.34.0 | `textApi=4` を維持。Code Builder 項目は非表示（公式を使う）。今回追加分は実機未確認 |
| 通常 | 1.26.63.01 | 限定対応。LocalPlayer 取得不可、GuiData はキャッシュヒントのみ、入力欄クリア処理なし |

プロファイル検証に失敗したビルドではフックを一切設置せず、オーバーレイに1行出して停止します（無言で何も起きない状態にはしません）。`F10` / `.eject`（`MoonlitEject`）で解放・再注入できます。

## 実装上の要点（v1.1.0 時点）

- **ヒープスキャン全廃**: ServerPlayer / LocalPlayer / GuiData 等の重い走査を削除し、イベント捕捉に置き換えました。入場前 inject は ctor フック捕捉、入場後 inject はサーバ側 GameMode イベント（ブロック設置・エンティティ攻撃・右クリックのいずれか1回）で捕捉します。採用条件は vtable 完全一致＋構造チェーン＋Inventory vtable 一致で、クライアント側候補は弾きます
- **authoritative 書き戻し**: 表示用書き込みに加え、統合サーバ側（ServerPlayer）へも書き込みます。未捕捉時は表示のみになります
- **TickFreeze**: sim 自体は止めず、凍結中だけブロック更新系処理をゲートします（pending / random tick、neighbor queue、BlockEntity tick、CircuitSystem、エンティティ tick 付与制御など計14フック、バイト照合付き・不一致時は自動 OFF）。ドア / ベッド / ピストンの相方除去は同期 setBlock 内のため、凍結中は入れ子の相方 air 化を保留し、Step / resume で再生します。Education は 11/14 の部分対応です
- **FlatLayers**: 内部は任意レイヤー対応で、`level.dat` の `FlatWorldLayers` JSON（`block_layers` + `biome_id`）に効きます。カスタム JSON は `preset_id:""` が必須です
- **Code Builder**: 通常版 exe に残る Code Builder 一式を使い、プラットフォーム WebView 実装が無い分は自前 WebView2 ホスト＋bridge JS 注入＋IPC 応答再現で MakeCode と接続します。`geteduclientinfo` の `header.version=17104896`（0x01050000）が V2 経路への切替キーです
- **NBT 編集**: 現在値のみ表示＋Compound / List 展開ツリー。BlockState は block+0xf8 の埋め込み serialization tag（`{name, states, version}`）の clone から取得します。BE 書き戻しは `BlockActor::load` 経由です
- **上限解放系**: エンチャント `lvl` は Short（-32768〜32767）。effect amplifier は実行中 65535 まで解放できますが、NBT 保存は Byte のため再読込で mod 256 に化けます。tp は座標クランプに加え outOfWorld / far ゲートも解除しています
- **設定保持**: DLL と同じフォルダの `MoonlitConfig.txt`（INI 風）にモジュール ON/OFF・設定値・Keybind・`.bind` を保存し、inject 時に復元します（ClickGui / Eject の enabled とリスト系は復元しません）

## 守っている制約

- 根拠なしのプロファイル値変更をしない。オフセット / ABI を推測で埋めない（未特定のものは自動 OFF または未対応表示にする）
- Education の `textApi=4`、shipping の `sendhook=2` を維持する
- `docs/` と `release/` はコミットしない
- 名前文字列の存在や参照ゼロから登録有無を断定しない（データ駆動 JSON 定義は静的走査に引っかからないことがあります）

## Education アドオン導入まわり

Education 1.26.34.0 のアドオン右上 `Play` を押すとワールドロードが進まない問題は、グローバルリソースパックの `contents.json` が実在しないファイルを列挙していたためでした。現在は導入済みパックを起動時に検証し、`contents.json` の再生成・余計なファイルの削除を含めて自動修復します（`docs/EDU_PLAY.md` の Self-repair）。
