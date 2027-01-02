#pragma once

#include "ProfileModel.h"
#include "ProfilePaint.h"

#include <newui/delegate.h>
#include <newui/subview.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace codetools
{
    // How busy each thread of a ProfileModel was over the recording's time: a lane for each, busiest first, over a time axis. Dragging
    // selects a part of the time for the model. Inside a ScrollView, of which it always fills the visible part.
    // Base: newui::SubView. Owner: the ScrollView it is put in (addChild).
    class ProfileTimeline : public newui::SubView
    {
    public:
        static constexpr float kLaneHeight = 26.0f;
        static constexpr float kAxisHeight = 18.0f;
        static constexpr float kLabelWidth = 130.0f;
        static constexpr float kMarkDistance = 80.0f;   // at least, between two times
        static constexpr float kShortestDrag = 4.0f;    // less is a click
        static constexpr std::size_t kMostLanes = 4;    // without scrolling

        explicit ProfileTimeline(ProfileModel& model);

        float wantedHeight() const;    // for its lanes, at most kMostLanes
        std::string rangeText() const; // "1.25 s to 2.40 s (1.15 s)"; empty without a selection

        newui::Delegate<ProfileTimeline> onEscape;

        void paint(BLContext& ctx) override;
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        struct Range
        {
            double from = 0.0;   // ns
            double to = 0.0;
        };
        bool ready() const;
        double lengthNs() const;
        double plotWidth() const;
        float lanesHeight() const;                 // of the visible part
        double timeAt(double x) const;             // ns, inside the recording
        double xOf(double ns) const;
        std::uint64_t exactness() const;           // ns that are about a pixel
        std::optional<Range> shownRange() const;   // the drag's, else the model's
        double busy(const profile::Lane& lane, std::size_t from, std::size_t to) const;   // parts; 1.0: a whole core
        std::string tipAt(const newui::Point& at) const;
        void refresh();
        void paintAxis(BLContext& ctx) const;

        ProfileModel* model_;   // null once it is gone
        std::shared_ptr<const profile::Profile> profile_;   // that lanes and length are of
        std::optional<float> dragFrom_;
        float dragTo_ = 0.0f;
        float scrolled_ = 0.0f;
        ProfileTip* tip_ = createOwned<ProfileTip>();
    };
}
