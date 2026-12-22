# native — 解析用 exe の取得方法

解析・シグネチャ検証用の `Minecraft.Windows.exe`（通常版 1.26.71.01）は、
ファイルサイズが大きいため git リポジトリには入れていません。
GitHub Release の添付ファイルとして配布しています。

## 取得方法

1. GitHub の Releases ページから **v1.1.0** を開く
   https://github.com/IQminecraft/MoonlitNBT/releases/tag/v1.1.0
2. 添付ファイル `Minecraft.Windows-1.26.71.01.exe` をダウンロードする
3. このフォルダの下に、次の名前で配置する

```
native/1.26.71.01/Minecraft.Windows.exe
```

配置した exe は `.gitignore` で git 管理外になっています。
うっかり commit してしまう心配はありません。

## ファイル情報

- バージョン: 通常版 1.26.71.01
- サイズ: 342,161,224 bytes
- SHA256: `8d9be19a58716ce402234cb84feafcc87ff34ba4264506ef08e80f699df8cdad`

ダウンロード後にハッシュが一致するか確認しておくと安心です。
