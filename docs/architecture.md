# タイトルで川が映るまで

[作品紹介](../README.md) / [作品側のコード](../Film/) / [描画側のコード](../Engine/) / [計測記録](performance.md)

## 1　どの景色を映すか

[Main.cpp](../Film/cpp/Main.cpp#L837) で、タイトルと本編のどちらから今回の一枚を受け取るかを決めます。
受け渡すのは「どの景色を、どこから、どんな光で見るか」をまとめた **SequenceFrame** です。

[TitleFrame.cpp](../Film/cpp/TitleFrame.cpp#L22) は、起動からの時間を48秒で割った余りを使います。
たとえば起動から88秒なら、二周目の40秒地点。森林が36秒なので、雲海に移って4秒です。

| 一周の中の時刻 | 画面 | コードで確かめる場所 |
| --- | --- | --- |
| 0秒以上、36秒未満 | 森林 | [川辺を進むカメラ](../Film/cpp/CinematicScene.cpp#L848) |
| 36秒以上、42秒未満 | 雲海 | [風に合わせて雲の位置を戻す](../Engine/shaders/VolumetricCloud.hlsl#L293) |
| 42秒以上、48秒未満 | 嵐 | [稲妻の周囲の雲に光を足す](../Engine/shaders/VolumetricCloud.hlsl#L270) |

[境目を調べるテスト](../Film/cpp/SceneSelfTests.cpp#L296) では、切り替えの直前と直後を比べます。Release版のEXEに `--sequence-self-test` を付けて実行できます。

## 2　木の後ろにある岩を隠す

[CreateDepthBuffer](../Engine/cpp/RendererDevice.cpp#L210) は、画面の点ごとに手前の物の奥行きを覚える表を作ります。
最初は一番遠い **1.0**。幹を描いて **0.3** と記録した場所に、その後ろの岩 **0.8** が来ても、幹の色が残ります。この数字は距離をメートルで表したものではありません。

## 3　川底と、川に映る森を重ねる

[Render](../Engine/cpp/Renderer.cpp#L306) で描く順番を決め、[RecordWaterPass](../Engine/cpp/RendererPasses.cpp#L645) で水面を描く準備をします。
各点の色を決める計算は [Water.hlsl](../Engine/shaders/Water.hlsl#L383) にあります。

水面を横から見るほど、木の映り込みが強くなります。反射が3割の点では、水を通って届く色は残りの7割です。
この割合を決めるのが [Fresnel](../Engine/shaders/Water.hlsl#L292) です。水面の小さな波ごとに向きが違うので、同じ木でも映り方が揺れます。

## 4　描き終わる前に、次の絵で上書きしない

[SubmitFrame](../Engine/cpp/Renderer.cpp#L804) でCPUがGPUに描画を頼み、命令の最後に通し番号を付けます。
例えば、使いたい作業場所の番号が12で、GPUが11までしか終えていなければ、[WaitForFrame](../Engine/cpp/Renderer.cpp#L959) は12の完了通知を待ちます。すでに12以上ならそのまま進みます。

画面が遅れたときは、表示を頼む **Present** の待ち時間、作業場所が空くまでの待ち時間、[GPUが実際に描いた時間](../Engine/cpp/GpuProfiler.cpp#L282) を見比べます。CPUとGPUは同時に動けるので、三つを単純に足すと同じ時間を二度数える場合があります。
