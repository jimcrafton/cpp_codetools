#pragma once

#include "ExplorerModel.h"

#include <newui/controllers.h>
#include <newui/items.h>

#include <optional>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // A row of the project explorer: expand glyph, a tinted icon, the name, then muted detail after it, and
    // any cells (ExplorerNode::cells) in right-aligned columns at the row's right edge, colored by tone.
    // Reads what it shows from the ExplorerTreeModel's node, not from the model's display string.
    class ExplorerItem : public newui::TreeItem
    {
    public:
        static constexpr float kCellWidth = 84.0f;   // one cell column
        static constexpr float kEdgePad = 8.0f;      // between the last column and the row's right edge
        static constexpr float kNameGap = 12.0f;     // between a name and its detail, or the first column
        static constexpr float kMinDetailWidth = 24.0f;   // less room than this and the detail is left out
        static constexpr float kBarNameWidth = 150.0f;    // a row with a heat bar gives its name this much, so the bars line up
        static constexpr float kBarHeight = 8.0f;
        static constexpr float kMinBarWidth = 24.0f;      // a narrower pane and the bar is left out

        static constexpr float kAddSize = 18.0f;          // the click area of a row's "+"
        // Where a row of this width has its "+", from the row's left edge.
        static float addLeft(float rowWidth) { return rowWidth - kEdgePad - kAddSize; }

        // A program's Run and Debug, each kAddSize wide, Debug at the edge.
        static float runLeft(float rowWidth) { return rowWidth - kEdgePad - 2.0f * kAddSize; }
        static constexpr const char* kRunIcon = "Images/icons/toolbar/run-start.svg";
        static constexpr const char* kDebugIcon = "Images/icons/toolbar/debug-start.svg";
        static constexpr int kButtonIconSize = 14;

        void paint(BLContext& ctx, const newui::Rect& rect, const std::vector<std::size_t>& path,
                   newui::TreeController& controller) override;
    };

    // The controller that makes ExplorerItems and names each row's icon (explorerIconFor).
    class ExplorerController : public newui::TreeController
    {
    public:
        static constexpr float kRowHeight = 22.0f;
        static constexpr float kIconSize = 16.0f;
        static constexpr float kIconGap = 6.0f;

        newui::TreeItem* createItem(const std::vector<std::size_t>& path) override;
        float itemHeight(std::size_t visibleIndex) const override;

        std::optional<std::string> iconFor(const std::vector<std::size_t>& path) const override;
        float iconSize() const override { return kIconSize; }
        float iconGap() const override { return kIconGap; }
    };
}
