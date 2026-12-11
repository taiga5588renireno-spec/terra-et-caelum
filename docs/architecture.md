# 設計の記録

## エンジンと作品の分離

描画基盤（Engine）と作品（Film）を分けています。
Engine は DirectX 12 のデバイス、スワップチェーン、描画パス、素材の読み込み、GPU 計測を持ち、
Film はシーンの進行、カメラ、描画設定を持ちます。

タイトルと本編で同じ描画を使うので、作品側は「どの画面をいつ出すか」だけを決め、
描画そのものは Engine に任せる形にしました。

| ファイル | 処理 |
| --- | --- |
| Engine/cpp/Renderer.cpp | 初期化と 1 フレームの進行 |
| Engine/cpp/RendererDevice.cpp | デバイス、スワップチェーン、描画先、GPU 同期 |
| Engine/cpp/RendererPasses.cpp | 影、反射、シーン描画、ポスト処理 |
| Engine/cpp/RendererCapture.cpp | GPU からフレームを読み戻して保存 |
| Engine/cpp/RendererAssets.cpp | メッシュ・テクスチャの読み込みと転送 |
| Engine/cpp/VolumetricCloud.cpp | 雲の密度生成とレイマーチング |
| Engine/cpp/WaterRenderer.cpp | 水の屈折と反射 |
| Engine/cpp/GpuProfiler.cpp | パスごとの GPU 時間の計測 |

## 計測

測った数字と課題は [performance.md](performance.md) にまとめています。
