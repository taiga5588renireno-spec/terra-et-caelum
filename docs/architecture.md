# 設計の記録

## エンジンと作品の分離

描画基盤（Engine）と作品（Film）を分けています。
Engine は DirectX 12 のデバイス、スワップチェーン、描画パス、素材の読み込み、GPU 計測を持ち、
Film はシーンの進行、カメラ、描画設定を持ちます。

| ファイル | 処理 |
| --- | --- |
| Engine/cpp/Renderer.cpp | 初期化と 1 フレームの進行 |
| Engine/cpp/RendererDevice.cpp | デバイス、スワップチェーン、描画先、GPU 同期 |
| Engine/cpp/RendererPasses.cpp | 影、反射、シーン描画、ポスト処理 |
| Engine/cpp/RendererCapture.cpp | GPU からフレームを読み戻して保存 |
| Engine/cpp/RendererAssets.cpp | メッシュ・テクスチャの読み込みと転送 |

## 計測

- 雲海：Preview 1080p で 3.39ms（RTX 3050 Laptop）
- 木の LOD：20.17ms → 16.66ms
- パスごとの GPU 時間は Engine/cpp/GpuProfiler.cpp で計測
