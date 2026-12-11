# 地と空 | TERRA ET CAELUM

![森林の川辺](docs/images/hero.jpg)

氷上の滑走跡から森林、雲海、嵐、晴れ間を巡る、DirectX 12 のリアルタイム映像作品です。
描画エンジンから自作し、自然の景色を実機で動く形にすることに取り組んでいます。
タイトルは森林 → 雲海 → 嵐 → 森林と約48秒で巡り、**Enter** で本編を再生します。

## 見どころ

- **雲海**：自作の FBM と 3 段階 Worley ノイズで密度を作り、レイマーチングで描画。Preview 1080p で 3.39ms（RTX 3050 Laptop 実測）
- **森林と川**：Blender で作った地形に、水の屈折・実景反射・霧を重ねた描画
- **木の LOD**：見た目の物量を減らさずに軽くし、フレーム時間を 20.17ms から 16.66ms へ短縮
- **GPU 計測**：パスごとの GPU 時間を測り、数字を見て最適化する仕組みを内蔵

## まず読んでほしいソース

1. [VolumetricCloud.cpp](Engine/cpp/VolumetricCloud.cpp) — 雲の密度生成とレイマーチング。半解像度＋時間再投影で 3.39ms まで落とした所
2. [WaterRenderer.cpp](Engine/cpp/WaterRenderer.cpp) — 川底の石と水面に映る木々を同時に見せる、水の屈折と反射
3. [GpuProfiler.cpp](Engine/cpp/GpuProfiler.cpp) — 描画パスごとの GPU 時間を測って、数字で最適化を決める仕組み

描画の流れは [Engine/cpp/Renderer.cpp](Engine/cpp/Renderer.cpp) の `Render` から追えます。

## 必要な環境

- Windows 10 / 11（x64）
- DirectX 12 対応 GPU
- Visual Studio（ワークロード「C++ によるデスクトップ開発」）。ビルドする場合だけ要ります

## 始め方

### 触ってみる

ビルドしなくても動かせる実行ファイルと素材は、[Releases](../../releases) の zip に入れています。
展開して `TERRA ET CAELUM.exe` を起動してください。

素材（メッシュ・テクスチャ・音）は容量が大きいので、リポジトリには入れていません。
コードだけをクローンしても、そのままでは動きません。

### ビルドする

1. Releases の zip から素材を取り出し、`Film/Assets/` に置く
2. WinPixEventRuntime の dll / lib を `Engine/ThirdParty/WinPixEventRuntime/bin/x64/` に置く
3. `Film/地と空.sln` を Visual Studio で開き、構成を `Release / x64` にしてビルドする

## 構成

| フォルダ | 内容 |
| --- | --- |
| [Engine](Engine/README.md) | DirectX 12 レンダラー、HLSL、GPU 計測 |
| [Film](Film/README.md) | 作品のシーン、カメラ、素材 |
| [docs](docs/architecture.md) | 設計と計測の記録 |
| [Licenses](Licenses/README.md) | 使っている第三者ライブラリと素材の出典 |

## 文書

- [docs/architecture.md](docs/architecture.md) — エンジンと作品の分け方、描画パスの流れ
- [docs/performance.md](docs/performance.md) — 測った数字と、今残っている課題

## ライセンス

コードは [MIT License](LICENSE) です。
第三者ライブラリと素材の出典は [Licenses/README.md](Licenses/README.md) にまとめています。
