# 地と空 | TERRA ET CAELUM

![森林の川辺](docs/images/hero.jpg)

氷上の滑走跡から森林、雲海、嵐、晴れ間を巡る、DirectX 12 のリアルタイム映像作品です。
描画エンジンから自作し、自然の景色を実機で動く形にすることに取り組んでいます。
タイトルは森林 → 雲海 → 嵐 → 森林と約48秒で巡り、**Enter** で本編を再生します。

## 写真の川が画面に映るまで

水面を上から見ると川底の石が見え、視線を下げると木々が映り込む。この変化を、カメラの角度に合わせて描いています。

| 見たいところ | コードの入口 | 注目したところ |
| --- | --- | --- |
| 演出 | [タイトルの時計](Film/cpp/TitleFrame.cpp#L22) → [森林のカメラ](Film/cpp/CinematicScene.cpp#L848) | 森林を36秒見せ、雲海と嵐に6秒ずつ使う。雲海から嵐だけは暗転を挟まない |
| 水面 | [一枚を描く順番](Engine/cpp/Renderer.cpp#L251) → [水の描画](Engine/cpp/RendererPasses.cpp#L763) → [映り込みの割合](Engine/shaders/Water.hlsl#L383) | 川底と反射用の景色を先に描き、水面の傾きで二つの色を混ぜる |
| 雲の奥行き | [雲の厚みと光](Engine/shaders/VolumetricCloud.hlsl#L168) → [前の画像の再利用](Engine/shaders/VolumetricCloud.hlsl#L293) | 風で雲が動く分も考えて、前の画面から同じ雲を探す |
| 森林の影 | [影を描く範囲](Engine/cpp/RendererPasses.cpp#L529) → [計測記録](docs/performance.md) | 水面にだけ映る木の影も残すため、カメラと反射の両方から必要な範囲を求める |
| 処理時間 | [GPUの完了確認](Engine/cpp/Renderer.cpp#L961) → [計測値をミリ秒に変換](Engine/cpp/GpuProfiler.cpp#L282) | CPUが待った時間と、GPUが絵を描いた時間を分けて調べる |

**計測記録**　木の距離に応じて形の細かさを変え、1枚の処理時間を20.17 msから16.66 msに短縮しました。雲の描画だけを測った値は3.39 msです（Preview 1080p、RTX 3050 Laptop）。[測定条件と残る課題](docs/performance.md)

[一枚の絵をコードで追う](docs/architecture.md) · [カメラ・地図編集・葉の縮小・音の実装](docs/architecture.md#操作や音をコードで追う) · [自動テスト](docs/architecture.md#動作を確かめる) · [作品を動かすための配布物](https://github.com/taiga5588renireno-spec/terra-et-caelum/releases)

## 必要な環境

- Windows 10 / 11（x64）
- DirectX 12 対応 GPU
- Visual Studio（ワークロード「C++ によるデスクトップ開発」）。ビルドする場合だけ要ります

## 始め方

### 触ってみる

ビルドしなくても動かせる実行ファイルと素材は、[Releases](https://github.com/taiga5588renireno-spec/terra-et-caelum/releases) の zip に入れています。
ZIPをすべて展開し、`TERRA ET CAELUM.exe` を起動してください。ロード画面の後に森林が映ります。Enterで本編が始まります。

通常起動は **1920×1080 / High** です。影と水面の反射、雲の描画に高画質設定を使います。解像度を変更するときは、展開先でPowerShellを開いて次のどちらかを実行します。

```powershell
# 2560×1440で見る
& '.\TERRA ET CAELUM.exe' --lichtung --size 2560 1440 --quality high

# 動作が重いときは1280×720で見る
& '.\TERRA ET CAELUM.exe' --lichtung --size 1280 720 --quality preview
```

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
