#pragma once

#include "ProfileLayout.h"
#include "ProfilePaint.h"

#include <newui/delegate.h>
#include <newui/subview.h>

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // The source files of a ProfileModel in their folders, as large as their lines or their time, and the darker the more time went to their
    // own code. A click on a file leaves only its functions in the list (ProfileModel::setFile); one on a folder zooms in on it, and one on
    // the title of the whole picture goes up again. Base: newui::SubView. Owner: the view in the tab's loaded tree that it fills (addChild).
    class CodeMapCanvas : public newui::SubView
    {
    public:
        static constexpr double kTitle = 18.0;   // of a folder
        static constexpr double kEdge = 2.0;

        explicit CodeMapCanvas(ProfileModel& model);

        void setSize(MapSize by);
        void zoomTo(const std::string& folder);   // its path; "": everything
        void zoomBack();

        // The file's source is wanted: a double-click or Enter.
        newui::Delegate<CodeMapCanvas, const MapFile&> onOpenFile;
        newui::Delegate<CodeMapCanvas> onEscape;

        void paint(BLContext& ctx) override;
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        // These two are worked out when they are asked for: nothing while the map is hidden.
        const std::vector<MapNode>& tree() const;
        const std::vector<MapBox>& boxes() const;
        std::optional<std::size_t> boxAt(const newui::Point& at) const;   // the innermost
        std::optional<std::size_t> currentBox() const;
        std::string nameOf(const MapBox& box) const;
        std::string tipOf(const MapBox& box) const;
        std::string emptyText() const;
        void goTo(const MapBox& box);   // makes it the current one; a file also the model's
        void press(const MapBox& box);
        void move(MapSide side);
        void openFile();
        bool handleKey(std::uint32_t key);

        ProfileModel* model_;   // null once it is gone
        MapSize by_ = MapSize::Lines;
        std::string zoom_;                  // a folder's path
        std::vector<std::string> back_;     // the zooms before
        std::string current_;               // the path of the box the keys move from
        bool filePressed_ = false;          // by the last press, so a double-click opens it
        // What tree_ and boxes_ are from.
        mutable std::shared_ptr<const ProfileNumbers> numbers_;
        mutable std::shared_ptr<const std::vector<MapFile>> files_;
        mutable std::vector<MapNode> tree_;
        mutable std::vector<MapBox> boxes_;
        mutable newui::Size boxesSize_{ -1.0f, -1.0f };   // negative: none
        ProfileTip* tip_ = createOwned<ProfileTip>();
    };

    // Which color is how much time, and how much of it has no file. Base: newui::SubView. Owner: the view in the tab's loaded tree that it
    // fills (addChild).
    class CodeMapLegend : public newui::SubView
    {
    public:
        explicit CodeMapLegend(ProfileModel& model);

        void paint(BLContext& ctx) override;
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        std::string elsewhereText() const;

        ProfileModel* model_;   // null once it is gone
        ProfileTip* tip_ = createOwned<ProfileTip>();
    };
}
