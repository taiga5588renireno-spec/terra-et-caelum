#pragma once

#include "CinematicSequence.h"

#include <algorithm>

namespace CinematicMenu
{
    enum class Page : unsigned { None, End };
    enum class Action { None, Replay, Exit };

    constexpr Page PageFor(CinematicStage stage)
    {

        if (stage == CinematicStage::End) return Page::End;
        return Page::None;
    }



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
