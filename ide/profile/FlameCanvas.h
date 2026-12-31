#pragma once

#include "ProfileLayout.h"
#include "ProfilePaint.h"

#include <newui/delegate.h>
#include <newui/subview.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // The call tree of a ProfileModel as a flame graph, callers above: the width is the share of the time, not when it was. A click picks
    // the function and zooms in on its box; Backspace goes back. Inside a ScrollView, of which it always fills the visible part.
    // Base: newui::SubView. Owner: the ScrollView it is put in (addChild).
    class FlameCanvas : public newui::SubView
    {
    public:
        static constexpr float kRowHeight = 20.0f;
        static constexpr double kNominalWidth = 2000.0;   // the rows that would show at this width can be scrolled to

        explicit FlameCanvas(ProfileModel& model);

        void zoomTo(std::uint32_t node);   // in the call tree; Profile::kNone: everything
        void zoomBack();

        // The function's source is wanted: a double-click or Enter.
        newui::Delegate<FlameCanvas, std::uint32_t> onOpenSource;
        newui::Delegate<FlameCanvas> onEscape;

        void paint(BLContext& ctx) override;
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        void refresh();     // after a change of the model
        void changed();     // other boxes: the zoom or the numbers
        const std::vector<FlameBox>& boxes() const;
        std::optional<std::size_t> boxAt(const newui::Point& at) const;
        std::optional<std::size_t> currentBox() const;
        std::uint32_t functionOf(const FlameBox& box) const;
        std::string nameOf(const FlameBox& box) const;
        std::string tipOf(const FlameBox& box) const;
        void goTo(std::size_t box);   // makes it the current one
        void moveSideways(bool right);
        void moveUp();
        void moveDown();
        void open();
        bool handleKey(std::uint32_t key);

        ProfileModel* model_;   // null once it is gone
        // Which the zoom and the boxes belong to.
        std::shared_ptr<const ProfileNumbers> numbers_;
        std::uint32_t zoom_ = profile::Profile::kNone;
        std::vector<std::uint32_t> back_;   // the zooms before
        std::uint32_t current_ = profile::Profile::kNone;   // the box the keys move from
        std::size_t rows_ = 0;
        float scrolled_ = 0.0f;
        mutable std::vector<FlameBox> boxes_;
        mutable double boxesWidth_ = -1.0;   // that boxes_ are for; negative: none
        ProfileTip* tip_ = createOwned<ProfileTip>();
    };

    // Which color is which module. Base: newui::SubView. Owner: the view in the tab's loaded tree that it fills (addChild).
    class ProfileLegend : public newui::SubView
    {
    public:
        explicit ProfileLegend(ProfileModel& model);

        void paint(BLContext& ctx) override;
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    private:
        ProfileModel* model_;   // null once it is gone
    };
}
