# Moonlit NBT Client

Minecraft Bedrock **1.26.63.01 / 1.26.70.03 / Preview 1.27.0.22 / Education 1.26.34.0** 用の注入型 DLL。
チャットから `.nbt` でアイテムの NBT を保存・適用し、**ITEM LIST**（クリエイティブ
一覧の全バリアントを並べ、クリックで空きスロットへ付与）と **ClickGui** を
ゲーム自身の UI レンダラに描く。

- 対象: `Minecraft.Windows.exe` 1.26.63.01 / 1.26.70.03 / Preview 1.27.0.22 /
  Education 1.26.34.0（RenderDragon / D3D12）
- 成果物: `build/Release/MoonlitNBT.dll`（**DLL 1 個だけ**。アイコン画像もロゴ PNG も同梱しない）
- **バージョンは exe から自動検出**して、内部のプロファイル表を切り替える
  （`src/client/game_profile.cpp` / `src/client/sig.cpp`）
- Preview 1.27.0.22 はタイトル画面で **プロファイル検証・18 シグネチャ解決・
  render / ctx ctor / flushText フック設置・チャット送信デツアー**まで実機確認済み。
  ワールド内の保存/読込と GuiData 取得はワールド読込後の確認が必要
- Education 1.26.34.0 は **プロファイル検証・18 シグネチャ解決・全フック設置・
  入力/TLS/アイテムマップ復号**まで実機確認済み。Education は別ブランチのため
  ctx vtable slot（fillRectangle 15 / flushText 6）、TextItem stride 0x60、
  TLS context +0x2800、item node +0x40 を個別に切り替える。GuiData は
  UI context ctor の ClientInstance（vtable RVA 0xCC6C210）から
  shared_ptr メンバー +0x648 を読んで取得し、ヒープ走査は行わない。
  カーソルは CI slot 311/312（grab/release）で切り替える
- Education 1.26.34.0 だけ、アドオン未導入時に **ClickGui を開かずに押せる
  `Play` ボタン**をゲーム内 UI で描く。押すと埋め込みリソースパックを
  `com.mojang\resource_packs\EducationCrackAddon` へ書き込み、
  `global_resource_packs.json` にヘッダUUIDを追加する。適用は**次回起動時**。
  既に導入済み（フォルダとUUIDの両方）ならボタンは非表示。
  Bedrock 通常版・Preview・版不明では表示しない。詳細は `docs/EDU_PLAY.md`。
- UI は**ゲーム自身の UI レンダラ**に描く（ImGui / DirectX フックなし）:
  ClickGui・ウォーターマーク・アイテム一覧パネルはすべて
  `MinecraftUIRenderContext` 経由（`src/client/draw/render_bridge.cpp`）
- チャットコマンドは**送信デツアーで遮断**してローカル実行する（サーバーへ出さない）
- UI 表示中は**攻撃・スイング・ホットバーホイールをゲーム側で抑止**する
  （`src/client/suppress.cpp`）

---

## できること（実機確認の状態は項目ごとに異なる）

> **現状（2026-12-11 最終）**: 文字描画（ウォーターマーク／ArrayList／パネル内文字・
> アイテム一覧・検索・フッター日本語）、Items UI（独立ウィンドウ・アイコングリッド・
> クリック give・カーソル解放・キー/マウス横取り）、ClickGui、
> **UI表示中の攻撃/スイング/ホイール抑止**、**チャットコマンド遮断**（送信デツアー）、
> `.bind` / `.help` は実機で動作確認済み。
> **アイテム一覧のデータソースはクリエイティブ一覧**（バリアント込み 2015 件 +
> レジストリ補完 492 件 = 2507 件）で、検索欄右の「全バリアント」チェックで
> 従来のレジストリ一覧（2109 件）と切り替えられる。開く/閉じるは一瞬で、
> クリック give は**空きスロット**へ入り、フッターに結果が出る。
> 既知の制約: **フェンスゲート類だけアイコンが出ない**（ゲームの HUD アイテム描画側の
> 制約。ツールチップと give は動作）。
> テストは **317 passed / 0 failed**。

| 操作 | 内容 |
|---|---|
| **Insert** | ClickGui の開閉（既定キーバインド。F4 は廃止した） |
| **`.help`** | コマンド一覧をチャットに1行ずつ表示 |
| **`.items [検索]`** | Items UI を開く（もう一度で閉じる。`.item` / `.itemlist` も同じ） |
| **`.give <item> [個数]`** | **空きスロット**へアイテムを出す（満杯なら手持ちへ。入った先をチャットに表示） |
| **`.bind <mod> <key>`** | モジュールをキーに割り当てる（例: `.bind clickgui insert` / `.bind clickgui none` で解除） |
| **`.nbt save`** / **`.nbt load`** | 手持ちの NBT を保存 / クリップボードの SNBT を適用 |
| **`.eject`** | 自分をアンロード（再注入できる状態に戻す） |
| **F6** | いま持っているアイテムの NBT を SNBT にして保存し、画面に表示 |
| **F7** | 保存した NBT を**いま持っているアイテム**へ適用（個数 64） |
| **F8** | 捕捉の ON/OFF（診断用。F6/F7 には不要） |
| **F9** | 保存済み SNBT を `MoonlitOut.txt` へ出力 |
| **F10** | 自分をアンロード（再注入できる状態に戻す） |

`.bind` のキー名は `insert` / `delete` / `home` / `end` / `pgup` / `pgdn` / `tab` /
`space` / `enter` / `escape` / 矢印 / `f1`〜`f12` / `a`〜`z` / `0`〜`9` / `none`
（解除）。バインドはセッション内で保持（設定ファイルへの保存は未実装）。
Items UI のクリック give も**空きスロット**へ入り、フッターに `✔ <名前> を give` が
1.5 秒表示される。

Items UI はクリックで付与する**独立ウィンドウ**（ClickGui とは排他）。
Esc（1回目で検索フォーカス解除、2回目で閉じる）/ タイトルバーの × / もう一度
`.items` で閉じる。アイコンはゲーム自身のアイテム描画を使う（`MoonlitFlags.txt`
の `itemicon=1|2` で段階確認。既定 0 = 検証が終わるまで無効）。
検索欄の右の**「全バリアント」**チェックで、クリエイティブ一覧（木材違い・
ポーション・エンチャント本等のバリアント込み）と通常のレジストリ一覧を切り替える。

### チャットコマンドの遮断（サーバーへ出さない）

- 既知コマンド（`.help` / `.nbt` / `.items` / `.item` / `.itemlist` / `.give` /
  `.bind` / `.eject`）は `ChatScreen::sendChat` の**デツアーで遮断**し、
  ワーカースレッドのキューで実行する。**送信パケットは作られない**。
- 遮断したら**入力欄をその場で空にする**（空にしないと、次の Enter が同じ行を
  再送してしまう：実測「何を打っても前のコマンドが実行される」）。
- それ以外の行（通常チャット・スラッシュコマンド・未知の `.foo`）は素通しする。
  つまり**コマンド名のタイポはサーバーへ流れる**（既知プレフィックスの所有だけを
  行う設計。`commands.hpp` に理由を明記）。
- `MoonlitFlags.txt` の `sendhook=2` で遮断が有効（`0`=無効 / `1`=観測のみ）。

### UI 表示中の入力（ゲーム側の抑止）

UI を開くと、カーソル解放・Raw Input 解除・ウィンドウサブクラス化に加えて、
**ゲーム本体の関数をフックして**次を止める（`src/client/suppress.cpp`）:

| 止めるもの | フック先 (1.26.70.3) |
|---|---|
| 攻撃トランザクション | `GameMode::attack` 0x3a75300 / `GameMode::slot14` 0x3a745f0 |
| 腕振り・スイング | `Player::swing` 0x35adf30 |
| ホイールでのホットバー変更 | `moveHotbarSelection` 0x20df970 / `setSelectedSlot` 0x355a5f0 |

フックは**設置時は無効**で、UI 表示中だけ有効化する（元コードへ戻すのは MinHook）。
ゲームが前面でなくなると UI は自動で閉じ、これらの抑止も解除される。

### 性能（実機計測、2026-12-11）

計測は `MoonlitFlags.txt` の `perf=1`（既定 off。off のときは relaxed load 1回で
ほぼゼロコスト）。5秒ごとに `perf[条件]` と `perf-sub[条件]` の2行だけ出す。

| 条件 | 自前処理 | flush | 備考 |
|---|---|---|---|
| GUI 非表示 | 0.09 ms/frame | 0.23 ms | 計測前は 0.86 / 7.90 ms |
| ClickGui | 0.10 ms/frame | 1.11 ms | 計測前は 1.27 / 9.26 ms |
| アイテム一覧 | スパイクのみ | 11.3 ms | うち 8.7 ms はゲームのアイコン描画（378個×約23µs） |

- アイテム一覧を開く時間: **14.0 s → 2.9 s**（残りはエンチャント本のラベル用 `ench` 読み）
- 一覧を閉じる時間: 数秒 → **3 ms**
- HUD の描画コスト: 12.03 ms/frame → **0.01 ms**（文字幅の再計測をやめた）

**入力遅延（フック配送遅延）**: `perf-sub` 行に `input latency avg/max` を出す。
計測のみ実装済みで、**対策（専用ポンプスレッドへの分離）は実装したが不安定だったため
現在は不採用**（対策時は avg 19.2 / max 125 ms → avg 0 / max 0 ms まで下がることを
実機で確認している。フリーズの原因究明が未完）。現状はワーカースレッドが
メッセージポンプを兼ねており、通常時は最大約 60 ms の配送遅延があり得る。

### アイテム一覧のデータソース

```
バリアントON : クリエイティブ一覧 (registry+0x428 → +0x18, stride 0xB0)
               + レジストリの未収録ID        = 実測 2015 + 492 = 2507 件
バリアントOFF: ItemRegistry 列挙            = 実測 2109 件
```

owner が無い/壊れている/読み取り中に再構築されたときは自動でレジストリ一覧へ
フォールバックし、フッターにその旨を出す（owner が後から生成されれば自動で戻る）。
give はクリックしたバリアント（id + aux + tag）を `commands::enqueueGive` で
ワーカースレッドへ渡す（チャット行を経由しない）。

**既知の制約**: **フェンスゲート類はアイコンが空欄**。実測で `Item*`・`block`・
描画用ブロック・count・aux がフェンスと同一だったため、ゲームの HUD アイテム描画
（`0xe63c0e0`）がゲートの見た目を返さないのが原因で、こちら側では直せない
（ツールチップと give は動作する）。

フィードバックは**ゲームのチャット**が主。チャットが使えない場合だけ
「ゲームが前面のときのみ表示される」オーバーレイにフォールバックする。
注入成功時の表示は**1 行だけ**（旧: vtables 数と操作説明の 2 行 + トースト）。

```
[ui] Moonlit NBT 注入成功
[ui] NBT save OK (項目数 5 / 103 バイト)
[ui] {Count:1b,Damage:0s,Name:"minecraft:diamond_sword",WasPickedUp:0b,
      tag:{Damage:0,ench:[{id:9s,lvl:5s}]}}
```

### save の出力（実データ）

```snbt
{Count:1b,Damage:0s,Name:"minecraft:diamond_sword",WasPickedUp:0b,
 tag:{Damage:0,ench:[{id:9s,lvl:5s}]}}

{Count:1b,Damage:0s,Name:"minecraft:golden_axe",WasPickedUp:0b}   ← NBT 無しでも成功
```

Horion と同じく `ItemStack::save` 相当の**アイテム全体**を書き出すので、
ユーザーデータを持たないアイテムでも save は成功する
（ユーザーデータは `tag` の下に入れ子にする）。

### load の確認方法

**書き込み先が本物かはポインタで判定する。** 実測:

```
F6: selectedItem=0x5e3760a00b8
F7: selectedItem=0x5e3760a00b8     ← 同じオブジェクト
F6: item=0x5e3760a00b8 count=64    ← 再 save も同じ
```

実機で確認した置き換え（いずれも**右クリックでゲームに再評価させた後**に再 save）:

| 操作 | 結果 |
|---|---|
| ダイヤ剣 `ench:[{id:9s,lvl:5s}]` → 鉄のツルハシ | ツルハシに**エンチャントの光沢**が出た |
| NBT 無しのアカシアの葉 → 光沢付きツルハシ | 光沢が**消えた** |

---

## ビルド

MSVC 不要。**MinGW-w64** だけでビルドできる。

```powershell
pwsh -File build.ps1 -Target all     # DLL + テスト
pwsh -File build.ps1 -Target dll     # DLL のみ
pwsh -File build.ps1 -Target tests   # テストのみ
```

ツールチェーンは PATH 上の `g++.exe`、または一般的な MinGW-w64 / Scoop の配置から
自動検出する。

### テスト

2026-12-11 の最終状態で `build/Release/*_tests.exe` を実行し、
**317 passed / 0 failed**（command_tests はコマンド所有判定・`.bind`・
`.help` を含む）。
実行方法: `pwsh -File build.ps1 -Target tests` の後、`build/Release/*_tests.exe` を実行。

---

## 注入とテスト（ゲームを再起動しない）

**注入ツール自体は同梱していない。** 任意の標準的な DLL インジェクタで
`build\Release\MoonlitNBT.dll` を `Minecraft.Windows.exe` に注入する。

`tools\reload.ps1` は、引数 `inject|eject <dll> <pid>` を受け付ける外部の注入ツールを
`-InjectorPath` で渡した場合だけ使える補助スクリプト
（その実行ファイルはこのリポジトリに含まれない）。

```powershell
pwsh -File tools\reload.ps1 -Mode inject -InjectorPath <injector.exe のパス>
pwsh -File tools\reload.ps1 -Mode eject  -InjectorPath <injector.exe のパス>
pwsh -File tools\reload.ps1 -Mode cycle  -InjectorPath <injector.exe のパス>
pwsh -File tools\reload.ps1 -Mode status
```

`LoadLibraryW` は**既にロード済みのモジュールに対して `DllMain` を再実行しない**。
古いコードが動き続けて「再注入したのに結果が変わらない」状態になるため、
**必ず eject してから inject する**（`cycle`）。

DLL がロードされている間はファイルがロックされるので、
ビルド前に `eject` しておくこと。

---

## 構成

```
src/
  core/     log / memory(PE解析・安全読み取り・ヒープ走査) / hooks / x64len / perf(計測)
  client/   game(アドレス) / game_profile(バージョン別テーブル) / gamenbt(ゲーム NBT 読み出し)
            transfer(save・load) / itemreg(アイテム登録簿) / version(名前とバージョン)
            player(LocalPlayer::getSelectedItem・インベントリ) / item_finder(診断フック)
            commands(.help/.nbt/.items/.give/.bind) / binds(.bind の表・キー名解析)
            uilink(コマンド層→UI層の1本の配線) / suppress(UI表示中のゲーム側抑止)
            gamechat(チャット出力・GuiData 特定) / chatinput(送信デツアー)
            draw/  draw(コマンドキュー + uiScale) / draw_game(ゲームUIレンダラの実装) /
                   render_bridge(フック・カーソル) / input + game_input(入力) / text_fit(UTF-8)
            modules/  module(基盤) / clickgui / hud(ウォーターマーク+ArrayList) /
                      itemlist_module(Items 独立UI・アイコングリッド) /
                      creative(クリエイティブ一覧の抽出) / creative_label(ラベル・SNBT)
            overlay(失敗時のみのフィードバック) / hotkeys / eject / diagout
  main.cpp  DllMain + MoonlitEject エクスポート
tests/      nbt / guard / synthetic / log / hook / abi / minhook / command / item / draw
tools/      reload.ps1(外部の注入ツールを渡した場合の補助スクリプト)
docs/       ARCHITECTURE.md / ITEM_LIST.md / HOTKEYS.md / TESTING.md
```

---

## 判明している重要事項

- **コア SDK クラスの RTTI はストリップ済み**（`.?AVCompoundTag@@` 等が無い）
- **`Tag::getId()` は live コピーの vtable slot 5**（死んだコピーは slot 25。
  両方試す実装にしてある）
- `CompoundTag` の RB ノード `+0x40` は**子 Tag のポインタではなく、
  子 Tag オブジェクトそのもの**（先頭 qword が子の vtable）
- `ListTag` の live レイアウトは `+0x08` first / `+0x10` last
- `ItemStack`: `+0x08` `WeakPtr<Item*>`, `+0x10` `CompoundTag*`,
  `+0x20` short aux, `+0x22` uint8 count
- `LocalPlayer::getSelectedItem` は vtable **slot 77**（`0x1402DB650`）

---

## 制限

- `.nbt load` と `.give` は**クライアント側**の書き換え／付与。画面には反映されるが、
  在庫トランザクションは送っていないので**ワールド再入場で戻る可能性がある**（未検証）。
  Horion の `.nbt load` も同じ性質。
- `.nbt load` の入力は**クリップボードの SNBT**（`tagbuild` がゲームの `CompoundTag` を構築）。
- **既知コマンドのタイポはサーバーへ流れる**（所有は既知プレフィックスのみ。
  `.giveaway` のような通常文を守るための設計）。
- Items UI の**フェンスゲート類だけアイコンが空欄**（ゲームの HUD アイテム描画が
  ゲートの見た目を返さないため。実測で `Item*`・block・描画用ブロック・count・aux が
  フェンスと同一であることを確認済み）。
  外部 PNG・プレースホルダ画像は**使わない**（`docs/ITEM_LIST.md`）。
- `.bind` の割り当ては**セッション内のみ**（設定ファイルへの保存は未実装）。
- **入力の配送遅延**（フックがワーカースレッドのポンプ待ちで最大約 60 ms）は
  計測のみ実装。ポンプ専用スレッド化は不安定だったため不採用。
- ホットキーは**ゲームウィンドウが前面のときだけ**反応する。
- 検証はローカルワールド（マイワールド）のみ。マルチプレイでは使わないこと。
