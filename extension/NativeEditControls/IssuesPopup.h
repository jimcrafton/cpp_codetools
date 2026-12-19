#pragma once

#include "IssuePeek.h"

#include <newui/geometry.h>
#include <newui/popuptool.h>
#include <newui/subview.h>
#include <newui/view.h>

namespace newui { class ListView; class Label; }

#include <cstddef>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // The Designer's "N problems" status-bar item opens this: a callout with the problems in a short
    // list, the selected one's surrounding source underneath (the error line marked and underlined),
    // `< 1 of N >` to step through them and an Open in editor button. Enter opens the selected problem
    // too, the arrow keys step, Esc closes. This view is the callout's content; the callout owns it.
    class CodeExcerptView;

    class IssuesPopup : public newui::SubView
    {
    public:
        static constexpr std::size_t kMaxVisibleRows = 3;   // more problems than this scroll in the list
        static constexpr float kWidth = 640.0f;
        static constexpr float kRowHeight = 30.0f;
        static constexpr float kPadding = 16.0f;   // between the callout's edge and what's in it
        static constexpr float kGap = 10.0f;
        static constexpr float kHeaderHeight = 30.0f;
        static constexpr float kFooterHeight = 34.0f;
        static constexpr float kNavButtonWidth = 30.0f;
        static constexpr float kOpenButtonWidth = 150.0f;

        // Opens the callout next to anchorScreenRect, inside owner's window. title is what the
        // problems are in (a file name). Returns the content (the callout frees it on dismiss) or
        // nullptr if there is nothing to show or it couldn't be created.
        static IssuesPopup* show(newui::View& owner, const newui::Rect& anchorScreenRect,
                                 const std::string& title, std::vector<IssuePeek> issues);

        // Open in editor (or Enter) on the selected problem, with its index, just before the popup is
        // dismissed. Runs inside the popup's own click: post the real work.
        newui::Delegate<IssuesPopup, std::size_t> onOpen;

        newui::PopupTool* popup() const { return popup_; }

    private:
        IssuesPopup(newui::PopupTool* popup, std::vector<IssuePeek> issues);

        void build(const newui::Rect& placementBounds, bool tailAtBottom, const std::string& title);
        void refresh();
        void step(int delta);
        void open();

        newui::PopupTool* popup_;   // our parent
        std::vector<IssuePeek> issues_;
        newui::ListView* list_ = nullptr;
        CodeExcerptView* excerpt_ = nullptr;
        newui::Label* counter_ = nullptr;
        std::size_t index_ = 0;
    };
}
