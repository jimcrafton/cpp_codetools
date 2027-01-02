#pragma once

#include <newui/controllers.h>
#include <newui/geometry.h>
#include <newui/subview.h>

#include <string>

namespace CodeToolsVsix
{
    class TooltipWindow;

    // The text shown beside the pointer, for a view that draws its own parts (a row's problems, a chip, a box in a graph). Its window is
    // a newui popup that never takes the focus, a click or the wheel: they all reach what is under it.
    // A newui::Controller, owned by the view it speaks for (createOwned); it owns its window.
    class HoverTooltip : public newui::Controller
    {
    public:
        // At a point on the screen (its top left corner), moved as far as needed to be on that monitor. `over` is the view it is about,
        // which must be in a window. Text is wrapped; empty text hides it.
        void show(const newui::SubView& over, const newui::Point& screen, const std::string& text);
        void hide();
        bool visible() const { return visible_; }

    private:
        TooltipWindow* window_ = nullptr;   // ours; made when first shown, and again when `over` has moved to another window
        bool visible_ = false;
    };
}
