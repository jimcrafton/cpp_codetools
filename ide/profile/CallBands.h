#pragma once

#include "ProfileLayout.h"
#include "ProfilePaint.h"

#include <newui/delegate.h>
#include <newui/subview.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // Who called the picked function of a ProfileModel, at the left, and what it called, at the right, with bands to its bar in the middle:
    // where a band meets the bar it is as high as its share of the time. A click or Enter goes to a function.
    // Base: newui::SubView. Owner: the view in the tab's loaded tree that it fills (addChild).
    class CallBands : public newui::SubView
    {
    public:
        explicit CallBands(ProfileModel& model);

        newui::Delegate<CallBands> onEscape;

        void paint(BLContext& ctx) override;
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        struct Place
        {
            bool callee = false;   // which side
            std::size_t index = 0;
        };
        std::vector<BandNode> side(bool callees) const;
        newui::Rect rectOf(const BandNode& node, bool callee) const;
        double boxWidth() const;
        double barLeft() const;
        std::string nameOf(const BandNode& node, bool callee) const;
        std::string tipOf(const BandNode& node, bool callee) const;
        std::optional<Place> placeAt(const newui::Point& at) const;
        void go(const Place& place);
        void move(std::uint32_t key);
        void paintSide(BLContext& ctx, bool callees) const;

        ProfileModel* model_;   // null once it is gone
        std::optional<std::uint32_t> shown_;   // the picked function that current_ is for
        std::optional<Place> current_;         // for the keys
        ProfileTip* tip_ = createOwned<ProfileTip>();
    };
}
