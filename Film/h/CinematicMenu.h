// ============================================================
// ファイル: CinematicMenu.h
// 終わった後のメニューで、どこを押したら何が起きるかだけを決める。描画は持たない。
// 絵の場所と当たり判定がずれないよう、判定は絵の大きさに合わせて行う。
// ============================================================
#pragma once

#include "CinematicSequence.h"

#include <algorithm>

// Pageは今出ている画面、Actionは押された結果。どちらもNoneは何も起きない。
namespace CinematicMenu
{
    enum class Page : unsigned { None, End };
    enum class Action { None, Replay, Exit };

    // stage: 今の場面。戻り値: 出すメニュー画面。End以外ではNone。
    constexpr Page PageFor(CinematicStage stage)
    {

        if (stage == CinematicStage::End) return Page::End;
        return Page::None;
    }



    // u, v: 画面内の位置（0〜1）。outputAspect: 出力の縦横比。
    // 1280x720の絵に合わせて位置を直してから当てるので、画面比が変わっても
    // ボタンの場所は絵とずれない。戻り値: 押されたボタン。外れていればNone。
    inline Action Hit(Page page, float u, float v, float outputAspect)
    {
        constexpr float canvasWidth = 1280.0f, canvasHeight = 720.0f;
        constexpr float canvasAspect = canvasWidth / canvasHeight;

        const float horizontalFit = std::min(1.0f, canvasAspect / outputAspect);
        const float verticalFit = std::min(1.0f, outputAspect / canvasAspect);
        const float x = ((u - .5f) / horizontalFit + .5f) * canvasWidth;
        const float y = ((v - .5f) / verticalFit + .5f) * canvasHeight;
        if (page == Page::End && y >= 422 && y <= 490)
        {
            if (x >= 390 && x <= 610) return Action::Replay;
            if (x >= 670 && x <= 890) return Action::Exit;
        }
        return Action::None;
    }
}
