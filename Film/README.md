# 地と空 | TERRA ET CAELUM

![森林の川辺](../docs/images/hero.jpg)

氷上の滑走跡から森林、雲海、嵐、晴れ間を巡るリアルタイム映像作品です。

- [起動と再生](cpp/Main.cpp#L837) → [タイトルの48秒](cpp/TitleFrame.cpp#L22) → [境目のテスト](cpp/SceneSelfTests.cpp#L296)
- [シーンの進行とカメラ](cpp/CinematicSequence.cpp)
- [シーンの描画設定](cpp/CinematicScene.cpp)
- [素材の一覧と音の設定](Assets)
- [素材の出典](素材の出典.txt)

[地と空.sln](地と空.sln) を Release / x64 でビルドすると、`build/LICHTUNG-terrain` に `TERRA ET CAELUM.exe` ができます。タイトルは森林 → 雲海 → 嵐 → 森林と周回します。Enterで本編を再生します。

[Engine](../Engine/README.md)
