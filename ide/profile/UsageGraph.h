#pragma once

#include "ProgramUsageModel.h"

#include <newui/delegate.h>
#include <newui/subview.h>

#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // One value of a ProgramUsageModel over the run's time: the CPU, or the private bytes. Draws at most one entry a pixel, from its
    // lowest to its highest value. The crosshair's time comes from the panel, which gives it to both graphs.
    // Base: newui::SubView. Owner: the view in the panel's loaded tree that it fills (addChild).
    class UsageGraph : public newui::SubView
    {
    public:
        static constexpr float kAxisHeight = 18.0f;     // the time axis's strip
        static constexpr float kScaleWidth = 58.0f;     // left of the plot: the top value
        static constexpr float kMarkDistance = 80.0f;   // at least, between two times on it
        static constexpr float kMarkSize = 8.0f;
        static constexpr float kMarkReach = 5.0f;       // either side of a mark that the pointer is on it
        static constexpr double kSmallestCores = 1.0;   // the axis goes to this or higher
        static constexpr double kSmallestBytes = 4.0 * (1 << 20);

        enum class Value
        {
            Cores,
            PrivateBytes
        };

        // `timeAxis`: with the times below the graph.
        UsageGraph(ProgramUsageModel& model, Value value, bool timeAxis);

        void setCrosshair(std::optional<profile::Clock::time_point> time);
        // The value at the crosshair ("1.8", "0.2 to 1.8" where points were joined); empty without one.
        std::string crosshairText() const;

        // The pointer is at that time; nullopt: it left.
        newui::Delegate<UsageGraph, std::optional<profile::Clock::time_point>> onPointer;

        // A mark was clicked.
        newui::Delegate<UsageGraph, const ProgramUsageModel::Mark&> onMarkClicked;

        void paint(BLContext& ctx) override;
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    private:
        double low(const profile::UsageHistory::Entry& entry) const;
        double high(const profile::UsageHistory::Entry& entry) const;
        std::string text(double value) const;
        std::string rangeText(const profile::UsageHistory::Entry& entry) const;
        double top() const;   // of the value axis
        float plotHeight() const;
        float plotWidth() const;   // right of kScaleWidth
        double xOf(profile::Clock::time_point time) const;
        const ProgramUsageModel::Mark* markAt(double x) const;   // the closest within reach; null without one
        void paintPauses(BLContext& ctx) const;
        void paintMarks(BLContext& ctx) const;
        void paintAxis(BLContext& ctx) const;
        void paintCrosshair(BLContext& ctx) const;

        ProgramUsageModel* model_;   // null once it is gone
        Value value_;
        bool timeAxis_;
        std::optional<profile::Clock::time_point> crosshair_;
    };
}
