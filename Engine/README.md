# Engine

描画の流れは [Renderer.cpp](cpp/Renderer.cpp) の `Render` から追えます。

| ファイル | 処理 |
| --- | --- |
| [Renderer.cpp](cpp/Renderer.cpp) | 初期化と1フレームの進行 |
| [RendererDevice.cpp](cpp/RendererDevice.cpp) | デバイス、スワップチェーン、描画先、GPU同期 |
| [RendererPasses.cpp](cpp/RendererPasses.cpp) | 影、反射、シーン描画、ポスト処理 |
| [RendererCapture.cpp](cpp/RendererCapture.cpp) | GPUからフレームを読み戻して保存 |
| [RendererAssets.cpp](cpp/RendererAssets.cpp) | メッシュ・テクスチャの読み込みと転送 |

[Renderer.h](h/Renderer.h)・[HLSL](shaders)・[GPU計測](cpp/GpuProfiler.cpp)・[地と空.sln](../Film/地と空.sln)
