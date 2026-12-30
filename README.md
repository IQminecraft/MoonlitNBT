# MoonlitNBT

<p align="center"><img src="icon.png" width="160" alt="MoonlitNBT icon"></p>

![MoonlitNBT screenshot](assets/screenshot.png)

Minecraft Bedrock 用の注入型 DLL クライアントです。ゲーム内 UI でモジュールを切り替えたり、アイテムの NBT を見て書き換えたりできます。

現在のバージョンは **v1.1.0** です。

## 対応バージョン

- Minecraft Bedrock 1.26.71.01（通常）
- Minecraft Bedrock 1.26.70.03（通常）
- Minecraft Preview 1.27.0.22
- Minecraft Education 1.26.34.0
- Minecraft Bedrock 1.26.63.01（限定対応、一部機能が使えません）

Preview / Education 向けの今回追加分は実機未確認です。

## 使い方

1. 対応バージョンの Minecraft を起動します。
2. `MoonlitNBT-v1.1.0.dll` を注入します。
3. **Insert** キーで設定 UI を開きます（メインメニュー左上の「Moonlit 設定」からも開けます）。
4. 左のカテゴリからモジュールを選び、ON / OFF や設定を変更します。
5. 終了するときは `.eject` コマンド、または **F10** で解放できます。

設定（モジュールの ON/OFF・設定値・キーバインド）は DLL と同じフォルダの `MoonlitConfig.txt` に保存され、次回注入時に復元されます。

> **バッジ付きモジュールについて**
> FlatLayers / NbtKeys / BlockNbtKeys / EntityNbtKeys には「ワールドに入る前に ON」バッジが付きます。ワールドに入った後に注入した場合は、ブロック設置・攻撃・右クリックのいずれかを1回行うと使えるようになります。

## できること

- **設定 UI / ClickGui**: Insert キーで開閉。カテゴリ別にモジュールを切り替え、キーバインドも設定できます
- **Items UI**: アイテム一覧をアイコンで表示。検索・フィルタ付きで、クリックで付与できます
- **NBT ツリー編集**（NbtKeys / BlockNbtKeys / EntityNbtKeys）: 手持ちアイテム・視点先ブロック・視点先エンティティの現在値を表示し、`{}` / `[]` の展開、値のその場編集、タグ追加ができます。BlockState（facing など）も表示されます
- **エンチャントエディタ**: 全42種、レベルは 32767 まで設定できます
- **NBT 保存・適用**: `.nbt save` / `.nbt load` で手持ちアイテムの NBT を保存・適用できます
- **EntityList**: エンティティを全種類一覧表示し、クリックで生成できます（生成できない種類は灰色表示）
- **FlatLayers**（1.26.71 のみ）: ワールド生成前にフラットワールドのレイヤー構成と Biome を編集できます。生成前に ON にしてください
- **TickFreeze**: 操作や保存は通したまま、ブロック更新・エンティティ・レッドストーンの伝播を止めます。攻撃や骨粉などの右クリックは貯められ、再開 / Step で反映されます。ドア・ベッド・ピストンの相方は凍結中は壊れません
- **FallingTimeKeep**: 落下中のブロックが消えずに落ち続けます
- **TpNoLimit / EffectNoLimit**: tp の座標制限（±30,000,000）と effect の強さ上限を解除します
- **ItemLockBypass**: `minecraft:item_lock` 付きアイテムのドロップ・インベントリ／コンテナ内移動の制限を解除します。1.26.71.01 / Preview 1.27.0.22 / Education 1.26.34.0 対応（他版では自動OFF）。ローカルワールド（統合サーバー含む）で有効です。リモートではクライアント側の制限は外れますが、サーバー側が item_lock を検証する場合（BDS / Realms 等）は拒否される可能性があります
- **Code Builder**（通常版・Preview）: MakeCode 画面を表示し、agent の作成・移動やブロック実行ができます。Education では標準機能があるため項目を表示しません
- **NoPhotoTransfer**: photo アイテムの転送要求を止めます
- **チャットコマンド**: `.help` / `.items` / `.give` / `.bind` / `.eject` など。クライアント専用コマンドはサーバーへ送信されません

## 注意

- ローカルワールドでの使用を想定しています。マルチプレイサーバーでの使用は想定していません
- effect の強さは保存時に Byte へ丸まるため、256 以上はワールド再読込で値が化けます
- 遠方への tp はチャンク生成に失敗したり落ちたりすることがあります。捨てワールドで試してください
- フェンスゲート類だけアイテム一覧でアイコンが表示されません（付与はできます）
- 対応していないビルドではフックを設置せず、画面に1行出して停止します。F10 / `.eject` で解放して再注入できます

## 技術者の方はコチラ

内部構造・仕組み・ファイル構成は [TECHNICAL.md](TECHNICAL.md) へどうぞ。
解析まとめサイト [mc-analysis](https://mc-analysis.topaz-gymnast-5d1.workers.dev) もあります。
