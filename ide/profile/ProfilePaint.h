#pragma once

#include <HoverTooltip.h>

#include <newui/font.h>
#include <newui/runloop.h>
#include <newui/subview.h>
#include <newui/uicolormanager.h>

#include <chrono>
#include <cstddef>
#include <string>

// What the pictures of a profile draw alike.
namespace codetools::profilepaint
{
    BLRgba32 colorOf(newui::UIColorRole role);
    // `color` over `under`, that much of it.
    BLRgba32 mixed(BLRgba32 color, BLRgba32 under, double part);
    // A module's color (ProfileModel::colorOf): the first three of the theme's that differ from each other with any color vision; gray for the others.
    BLRgba32 moduleColor(std::size_t slot);
    // Pale, for text on it. The pale ones are hard to tell apart: draw some of moduleColor() too.
    BLRgba32 moduleFill(std::size_t slot);

    // `top`: of the line.
    void drawText(BLContext& ctx, const newui::Font& font, double x, double top, const std::string& text, BLRgba32 color);
    // Its start, with an ellipsis, when it is wider than that; empty when not even three letters fit.
    std::string fitted(const newui::Font& font, const std::string& text, double width);
}

namespace codetools
{
    // The tooltip of a profile's lists and pictures. It comes when the pointer has rested, below it, and goes by itself when the pointer is
    // elsewhere, its tab is hidden or something else lies over it: nothing tells a view that, and the tip would take the clicks of what is
    // under it. A plain value in the view that uses it; no component.
    class ProfileTip
    {
    public:
        static constexpr std::chrono::milliseconds kRest{ 400 };

        ProfileTip() = default;
        ProfileTip(const ProfileTip&) = delete;
        ProfileTip& operator=(const ProfileTip&) = delete;
        ~ProfileTip() { hide(); }

        // The pointer moved to `at` in `view`, where that is to be said; empty: nothing.
        void over(const newui::SubView& view, const newui::Point& at, const std::string& text);
        void hide();   // until the pointer moves

    private:
        bool pointerIsThere() const;
        bool tick();   // true: again

        CodeToolsVsix::HoverTooltip tip_;
        HWND window_ = nullptr;
        POINT at_{ -1, -1 };   // on the screen
        std::string text_;
        newui::RunLoop::TimerHandle timer_ = newui::RunLoop::kInvalidTimerHandle;
    };
}
