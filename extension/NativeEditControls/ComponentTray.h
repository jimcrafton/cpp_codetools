#pragma once

#include <newui/component.h>
#include <newui/delegate.h>
#include <newui/geometry.h>
#include <newui/subview.h>

#include <string>

#include <optional>
#include <vector>

namespace newui
{
    class TextField;
}

namespace CodeToolsVsix
{
    // The Designer's component tray, under the canvas: a chip for each controller or model the design root owns (what a
    // saved file lists in its "components"). Clicking a chip fires onComponentClicked; selecting it is the caller's.
    // Double-clicking one edits its name in place: Enter or clicking away fires onRenameRequested, Escape cancels.
    // Owned by the Workspace's design page.
    class ComponentTray : public newui::SubView
    {
    public:
        static constexpr float kHeight = 40.0f;
        static constexpr float kChipHeight = 26.0f;
        static constexpr float kChipPadding = 8.0f;
        static constexpr float kChipGap = 6.0f;
        static constexpr float kIconSize = 15.0f;
        static constexpr float kIconGap = 6.0f;
        static constexpr float kCornerRadius = 4.0f;
        static constexpr float kMaxChipWidth = 220.0f;

        ComponentTray();

        // Whether component belongs in a tray: a controller, model or component of the application's own class
        // (a ComponentProxy) that isn't an internal part.
        static bool isTrayComponent(const newui::Component& component);
        // root's tray components, in the order it owns them.
        static std::vector<newui::Component*> trayComponentsOf(const newui::Component& root);

        // Shows root's tray components; refresh() re-reads them after root's components change.
        void setRoot(newui::Component* root);
        newui::Component* root() const { return root_; }
        void refresh();

        const std::vector<newui::Component*>& shown() const { return shown_; }
        newui::Component* selected() const { return selected_; }
        // Highlights component's chip (nullptr: none). Not one of shown(): none.
        void setSelected(newui::Component* component);

        // The chip rect for shown()[index], in this view's coordinates; the component at pt, or nullptr.
        newui::Rect chipRect(std::size_t index) const;
        newui::Component* componentAt(const newui::Point& pt) const;

        newui::Delegate<ComponentTray, newui::Component*> onComponentClicked;
        // The name typed for a chip (not checked; the caller renames it or refuses).
        newui::Delegate<ComponentTray, newui::Component*, const std::string&> onRenameRequested;

        // Shows the name field over component's chip; commitRename() / cancelRename() end it.
        void beginRename(newui::Component* component);
        void commitRename();
        void cancelRename();
        newui::Component* renaming() const { return renaming_; }
        newui::TextField* renameField() const { return renameField_; }

        void paint(BLContext& ctx) override;

    private:
        newui::SyncReturn handleMouseDown(newui::View& sender, const newui::Point& pt, std::uint32_t btnMask,
            std::uint32_t keyMask);
        newui::SyncReturn handleMouseDblClick(newui::View& sender, const newui::Point& pt, std::uint32_t btnMask,
            std::uint32_t keyMask);
        newui::SyncReturn handleRenameReturn(newui::TextField& sender);
        newui::SyncReturn handleRenameLostFocus(newui::View& sender);
        newui::SyncReturn handleRenameKeyDown(newui::View& sender, std::uint32_t keyMask, int keyCharVal, int repeatCount,
            std::uint32_t VKeyCode);
        void endRenameField();
        void forget(newui::Component* component);
        std::string chipLabel(const newui::Component& component) const;
        float chipWidth(const newui::Component& component) const;

        newui::Component* root_ = nullptr;
        newui::ScopedConnection rootFreeing_;
        std::vector<newui::Component*> shown_;
        std::vector<newui::ScopedConnection> shownFreeing_;
        newui::Component* selected_ = nullptr;
        newui::Component* renaming_ = nullptr;
        newui::TextField* renameField_ = nullptr;   // made on first use, a child of this
    };
}
