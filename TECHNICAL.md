# MoonlitNBT — 技術者向け

fork して改造したり、新しい Minecraft バージョンへ対応させたりするときに、
参考になるかもしれないメモです。利用者向けの説明は [README.md](README.md) の方にあります。
静的解析の詳細（オフセットの見つけ方・構造・検証結果）は解析まとめサイトにあります。

- **mc-analysis**: https://mc-analysis.topaz-gymnast-5d1.workers.dev

## 全体像

MoonlitNBT は Windows 11 向けの注入型 DLL フッククライアントです。
アドオンでも LeviLamina 基盤でもなく、ゲーム本体（`Minecraft.Windows.exe`）の
プロセス内に DLL を注入し、関数フックとシグネチャスキャンで内部へ接続します。
描画は独自オーバーレイではなく、ゲーム自身の UI レンダラに描画コマンドを積む方式です。

![全体像](assets/technical-overview.webp)

## 起動から終了までの流れ

```mermaid
sequenceDiagram
    participant U as 利用者
    participant D as MoonlitNBT.dll
    participant G as ゲーム本体
    U->>G: DLL を注入
    D->>D: exe バージョン検出 → プロファイル選択
    alt プロファイル検証に失敗
        D->>U: オーバーレイに1行表示して停止（フックなし）
    else 検証 OK
        D->>G: シグネチャスキャン → フック一括設置
        D->>D: MoonlitConfig.txt から設定復元
        D->>U: 右上トーストで注入完了を通知
        loop プレイ中
            G->>D: フック経由イベント（描画・入力・tick・チャット等）
            D->>G: モジュール処理 / UI 描画コマンド
        end
        U->>D: F10 / .eject
        D->>G: フック解除・状態復元して解放
    end
```

ポイント:

- バージョン文字列の唯一の定義は `src/client/version.hpp` の `mc::kClientVersion`。
  ウォーターマークとログの起動行もこの値を使います。
- 対応していないビルドではフックを一切設置せず、画面に1行出して止まります。
  「無言で何も起きない」状態にはしないのが方針です。
- 設定（モジュール ON/OFF・設定値・キーバインド・`.bind`）は DLL と同じフォルダの
  `MoonlitConfig.txt`（INI 風）に保存され、注入時に復元されます。
  ClickGui / Eject の enabled と、押したら開くリスト系 UI の状態は復元しません。

## 対応プロファイル

exe からバージョンを自動検出し、内部のプロファイル表（シグネチャ・オフセット・
vtable スロット等）を切り替えます。プロファイルの実体は
`src/client/game_profile.cpp` / `.hpp` です。

| Edition | Version | 備考 |
|---|---|---|
| 通常 | 1.26.71.01 | 主対象。解析用 exe は GitHub Release 添付（`native/README.md` 参照） |
| 通常 | 1.26.70.03 | |
| Preview | 1.27.0.22 | v1.1.0 追加分は実機未確認 |
| Education | 1.26.34.0 | `textApi=4` を維持。Code Builder 項目は非表示（公式を使う） |
| 通常 | 1.26.63.01 | 限定対応。LocalPlayer 取得不可、GuiData はキャッシュヒントのみ、入力欄クリア処理なし |

解析・シグネチャ検証用の exe（1.26.71.01）は、容量の都合で git には入れず
GitHub Release の添付ファイルとして配布しています。取得方法と配置先は
`native/README.md` を見てください。

### 新バージョンへ対応させるときの進め方（経験談）

だいたいこんな流れで進めると、詰まりにくいと思います。

1. まずは新しい exe を用意して、既存プロファイルのシグネチャがそのまま当たるか
   確かめてみるのがおすすめです
   （シグネチャは決定的で、実行ごとに結果は変わりません）。
2. 当たらないものは、mc-analysis の該当テーマ（見つけ方・構造）を眺めると
   再特定の手がかりが見つかることが多いです。
   名前文字列の存在や参照ゼロだけで登録有無を決めてしまうと、
   外れることがあるので注意です
   （データ駆動 JSON 定義は静的走査に引っかからないことがあります）。
3. プロファイル表に新バージョン分を足すときは、バイト照合で不一致なら
   その機能だけ自動 OFF / 未対応表示になる形にしておくと安心です。
   オフセットや ABI を推測で埋めると、後で原因不明の落ち方をしやすいです。
4. ビルドしたらテスト（`tests/`、現在15本）を通して、実機で
   注入 → UI 表示 → 主要モジュール → eject まで一通り触っておくと、
   大きな問題はだいたいそこで見つかります。

## 仕組みの要点

### フックとシグネチャ

- `src/core/` が基盤です。`funchook`（インラインフック）、`memory`（読み書き・
  VirtualQuery キャッシュ）、`x64len`（命令長デコード）、`log`、`perf` など。
- 関数アドレスは固定 RVA ではなく、原則シグネチャスキャン（`src/client/sig.cpp`）で
  解決します。inject 時のスキャンは最希少バイトをアンカーに並列化してあります。
- フックはバイト照合付きで、想定と違うバイト列なら設置しません。

### プレイヤー捕捉（ヒープスキャンなし）

重いヒープ走査は全廃し、イベント捕捉に置き換えています。

```mermaid
flowchart TD
    Inject["DLL 注入"] --> When{"ワールド入場前？"}
    When -->|"入場前"| Ctor["ServerPlayer ctor フックで捕捉（即時）"]
    When -->|"入場後"| Event["サーバ側 GameMode イベント待ち<br/>ブロック設置 / 攻撃 / 右クリックのいずれか1回"]
    Event --> Verify{"vtable 完全一致<br/>＋構造チェーン<br/>＋Inventory vtable 一致？"}
    Verify -->|"OK"| Captured["ServerPlayer 捕捉完了<br/>authoritative 書き戻し有効"]
    Verify -->|"NG（クライアント側候補等）"| Event
    Ctor --> Captured
```

- authoritative 書き戻し: 表示用（クライアント側）の書き込みに加え、
  統合サーバ側（ServerPlayer）へも書き込みます。未捕捉の間は表示のみになります。
- そのため FlatLayers / NbtKeys / BlockNbtKeys / EntityNbtKeys には
  「ワールドに入る前に ON」バッジが付きます（入場後注入でも上記1アクションで使えます）。
- LocalPlayer は ClientInstance の vtable スロット経由、GuiData は CI 経由のみで取得します。

### UI 描画

- ゲームの矩形 fill 等の描画コマンドを積む方式のため、本物の AA 曲線
  （角丸のアンチエイリアス）は現行経路では出せません。独自 D3D / ImGui
  オーバーレイは将来課題として保留中です。
- 設定 UI と ClickGui は `src/client/modules/ui_common.hpp`（uikit）に一本化されています。
  左カテゴリ（Visual / World / Misc）→ 右モジュール一覧 → 名前クリックで詳細、
  という構成で、旧形式 ClickGui は設定で切替できます。
- 入力は `src/client/draw/`（input / game_input / render_bridge）と
  `src/client/inputhook.cpp` が担当。UI 表示中のクリック貫通防止、
  文字入力中のキーバインド誤反応防止、JIS キーボード対応（`_`・コロン・Shift 追跡）はここです。

### モジュール

各機能は `src/client/modules/` のモジュールとして実装され、
`bootstrap.cpp` で登録、`module.cpp` / `config.cpp` が ON/OFF・設定・保存を担います。
新しい機能を足すときは、既存モジュールを1つ写して登録するのが早道だと思います。

主なモジュールと内部の仕組み:

| モジュール | 仕組み |
|---|---|
| NbtKeys / BlockNbtKeys / EntityNbtKeys | 現在値のみ表示＋Compound `{}` / List `[]` 展開ツリー。BlockState は block+0xf8 の埋め込み serialization tag（`{name, states, version}`）の clone から取得。BE 書き戻しは `BlockActor::load` 経由 |
| エンチャントエディタ | NbtKeys のタブ。全42種、`lvl` は Short のため上限 32767 |
| FlatLayers | 内部は任意レイヤー対応。`level.dat` の `FlatWorldLayers` JSON（`block_layers` + `biome_id`）に効く。カスタム JSON は `preset_id:""` が必須。71 のみ |
| TickFreeze | sim 自体は止めず、凍結中だけブロック更新系をゲート（pending / random tick、neighbor queue、BlockEntity tick、CircuitSystem、エンティティ tick 付与制御など計14フック、バイト照合付き・不一致時自動 OFF）。攻撃・骨粉等の右クリックはキューに貯めて Step / resume で再生。ドア / ベッド / ピストンの相方除去は同期 setBlock 内のため、凍結中は入れ子の相方 air 化を保留して解除時に再生。Education は 11/14 の部分対応 |
| FallingTimeKeep | falling_block の Time を毎 tick 0 に戻して落下を永続化 |
| TpNoLimit / EffectNoLimit | tp の座標クランプに加え outOfWorld / far ゲートも解除。effect amplifier は実行中 65535 まで解放できるが、NBT 保存は Byte のため再読込で mod 256 に化ける |
| Code Builder | 通常版 exe に残る Code Builder 一式を使い、プラットフォーム WebView 実装が無い分は自前 WebView2 ホスト（`codebuilder_webview.cpp`）＋bridge JS 注入＋IPC 応答再現（`codebuilder_companion.cpp`）で MakeCode と接続。`geteduclientinfo` の `header.version=17104896`（0x01050000）が V2 経路への切替キー |
| EntityList | Level の定義マップを列挙して全種類表示。生成は生成本体の直接呼び出し |
| Items UI | アイテムレジストリ列挙＋ゲーム内アイコン描画。初表示時のみ全取得 |

### NBT

`src/nbt/` にタグ実装（`tag`）、バイナリ NBT（`binary_nbt`）、
Mojangson（SNBT）パーサ（`mojangson`）があります。ゲーム側の CompoundTag との
相互変換は `src/client/gamenbt.cpp` / `tagbuild.cpp` が担当します。

### チャットコマンド

`.help` / `.items` / `.give` / `.nbt save|load` / `.bind` / `.eject` など
（`src/client/commands.cpp`）。クライアント専用コマンドはサーバーへ送信されません。
スラッシュ行は TextPacket にならないので、そこはハマりやすいポイントです（ゲーム側の分岐仕様）。

## ファイル構成（おおまか）

```text
MoonlitNBT/
├── README.md            利用者向け説明
├── TECHNICAL.md         このファイル
├── LICENSE              MIT
├── icon.png
├── assets/              TECHNICAL.md 用の図
│   └── technical-overview.webp
├── build.ps1            ビルドスクリプト
├── native/              解析用 exe の取得案内（exe 本体は Release 添付）
│   ├── README.md
│   └── 1.26.71.01/Minecraft.Windows.exe   ← Release から取得して配置（git 管理外）
├── src/
│   ├── main.cpp         DLL エントリ
│   ├── core/            フック・メモリ・ログ等の基盤
│   ├── nbt/             タグ・バイナリ NBT・Mojangson
│   └── client/
│       ├── version.hpp        バージョン文字列の唯一の定義
│       ├── game_profile.*     バージョン判定・プロファイル表
│       ├── sig.*              シグネチャスキャン
│       ├── player.* / instance.* / game.*   ゲーム内部への接続
│       ├── commands.*         チャットコマンド
│       ├── codebuilder_*      Code Builder（WebView2 ホスト・IPC・パック）
│       ├── education*         Education 向け処理
│       ├── draw/              描画・入力ブリッジ
│       └── modules/           各機能モジュール＋設定 UI / ClickGui
├── tests/               テスト（15本）
├── third_party/         同梱ライブラリ
└── tools/               補助ツール（別プロジェクト含む、原則コミット対象外のものあり）
```

`docs/` と `release/` はローカル作業用なので、コミット対象から外してあります。

## ビルド

- Windows 11 + Visual Studio 系ツールチェーン想定です。詳しくは `build.ps1` を見ると分かります。
- 成果物は `build/Release/MoonlitNBT.dll`。配布名は `MoonlitNBT-v<version>.dll`。
- ゲームが DLL を掴んでいて上書きできないときは、旧 DLL をリネーム退避してから差し替えるとうまくいきます。

## fork するときのアドバイス

触っていて分かった、知っておくと楽なポイントです。

- プロファイル値は、根拠があるものだけ変えるのがおすすめです。
  オフセット / ABI を推測で埋めるより、未特定のものは自動 OFF か
  未対応表示にしておく方が、原因の切り分けがずっと楽になります。
- Education の `textApi=4` と shipping の `sendhook=2` は、
  そのままにしておくと無難です。
- 既に解析済み・実装済みの部分は、再解析しなくても再利用できるものが多いです
  （mc-analysis にテーマ別にまとまっています）。
- 実機確認していないものは「未確認」と書いておくと、後で自分も他人も迷いません。
  特に Preview / Education 向けの追加分は、版ごとに確認範囲が違います。
- Education アドオン導入まわり: グローバルリソースパックの `contents.json` が
  実在しないファイルを列挙しているとワールドロードが進まない問題があり、
  現在は起動時に検証して自動修復します。
