# タイトルで川が映るまで

[作品紹介](../README.md) / [作品側のコード](../Film/) / [描画側のコード](../Engine/) / [計測記録](performance.md)

## 1　どの景色を映すか

[Main.cpp](../Film/cpp/Main.cpp#L867) で、タイトルと本編のどちらから今回の一枚を受け取るかを決めます。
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

[Render](../Engine/cpp/Renderer.cpp#L308) で描く順番を決め、[RecordWaterPass](../Engine/cpp/RendererPasses.cpp#L645) で水面を描く準備をします。
各点の色を決める計算は [Water.hlsl](../Engine/shaders/Water.hlsl#L383) にあります。

水面を横から見るほど、木の映り込みが強くなります。反射が3割の点では、水を通って届く色は残りの7割です。
この割合を決めるのが [Fresnel](../Engine/shaders/Water.hlsl#L292) です。水面の小さな波ごとに向きが違うので、同じ木でも映り方が揺れます。

## 4　描き終わる前に、次の絵で上書きしない

[SubmitFrame](../Engine/cpp/Renderer.cpp#L806) でCPUがGPUに描画を頼み、命令の最後に通し番号を付けます。
例えば、使いたい作業場所の番号が12で、GPUが11までしか終えていなければ、[WaitForFrame](../Engine/cpp/Renderer.cpp#L961) は12の完了通知を待ちます。すでに12以上ならそのまま進みます。

画面が遅れたときは、表示を頼む **Present** の待ち時間、作業場所が空くまでの待ち時間、[GPUが実際に描いた時間](../Engine/cpp/GpuProfiler.cpp#L282) を見比べます。CPUとGPUは同時に動けるので、三つを単純に足すと同じ時間を二度数える場合があります。

## 操作や音をコードで追う

### 斜めに移動すると速くなるのを防ぐ

[CameraInput.cpp](../Film/cpp/CameraInput.cpp#L47) で W と D を押すと、前に1、右に1という入力が渡ります。方眼紙で右に一マス、上に一マス進んだ先までの直線距離は約1.41マスです。そのまま進めると、斜め移動だけ約41%速くなります。

[FreeCamera::Move](../Engine/cpp/FreeCamera.cpp#L59) は入力の長さが1を超えたときだけ、その長さで割ります。[移動距離のテスト](../Film/cpp/SceneSelfTests.cpp#L317) では、正面と斜めに0.02秒ずつ動いて距離を比べています。

### 地図で木を動かす

[木を選ぶ](../Film/cpp/SceneMapWindow.cpp#L430) → [マウスの動きをメートルに直す](../Film/cpp/SceneMapWindow.cpp#L471) → [変更を保存して読み直す](../Film/cpp/SceneMapWindow.cpp#L536)

例えば地図で1メートルが8ピクセルなら、右に32ピクセル動かすと木は右へ4メートル動きます。画面の下方向は手前にあたるため、下にドラッグすると奥行きの値は減ります。[地図の拡大処理](../Film/cpp/SceneMapWindow.cpp#L227) も同じ向きの約束を使っています。

### 遠くの葉が消えるのを防ぐ

[AssetTexture.cpp](../Engine/cpp/AssetTexture.cpp#L143) では、遠くにある木のために、小さくした葉の画像も用意します。透明なすき間と葉をまとめて平均すると、葉まで半透明になり、描画時にすき間と判定されることがあります。そこで、縮小前と同じくらいの面積が葉として残るように、透明度の値に掛ける倍率を探します。

### 雷が光ってから音が届くまで

[AudioSystem.cpp](../Engine/cpp/AudioSystem.cpp#L347) では音が1秒で343メートル進むとしています。10秒目に686メートル先で光った雷は12秒目に聞こえます。11秒目に目の前で光った雷のほうが先に聞こえるので、音が届く時刻で並べ直します。

[AudioTrack.cpp](../Engine/cpp/AudioTrack.cpp#L53) では、カメラの高さに合わせて川の音を変えます。森林を繰り返すときは、前の周の終わりの音量から0.7秒かけて新しい位置の音量に近づけます。

## 動作を確かめる

[ビルド手順](../README.md#ビルドする) に従って素材を用意し、Release x64 の実行ファイルがあるフォルダーで以下を実行します。PowerShellで各コマンドを実行した直後に `$LASTEXITCODE` を確認してください。0なら成功です。

```powershell
& '.\TERRA ET CAELUM.exe' --sequence-self-test | Out-Null
$LASTEXITCODE
& '.\TERRA ET CAELUM.exe' --audio-self-test | Out-Null
$LASTEXITCODE
$folder = 'map-check-' + (Get-Date -Format yyyyMMddHHmmss)
& '.\TERRA ET CAELUM.exe' --scene-map-self-test $folder | Out-Null
$LASTEXITCODE
```

音声テストは `audio-test-report.json` の `voiceCasesExecuted` が true なら実際の再生まで確認しています。地図テストは指定フォルダーに `SceneLayout.txt` を保存します。すでに同名のフォルダーがある場合は、上書きを避けて終了コード2を返します。
