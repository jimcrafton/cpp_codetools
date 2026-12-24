#pragma once

#include "TerminalProfiles.h"

#include <newui/subview.h>

#include <cstddef>
#include <string>
#include <vector>

namespace newui
{
    class Label;
}

namespace codetools
{
    class TerminalTabStrip;
    class TerminalView;

    // What the Terminal panel shows: the tabs and the selected one's terminal. There is always a tab; what runs in it, and
    // what closing one means, is TerminalController's.
    // Base: newui::SubView. Owner: the dock panel's body (addChild).
    class TerminalPanel : public newui::SubView
    {
    public:
        static constexpr std::size_t npos = static_cast<std::size_t>(-1);

        TerminalPanel();

        std::size_t count() const { return tabs_.size(); }
        TerminalView* view(std::size_t index) const { return tabs_[index].view; }
        const TerminalProfile& profile(std::size_t index) const { return tabs_[index].profile; }
        std::size_t indexOf(const TerminalView* view) const;   // npos: not there
        std::size_t selected() const { return selected_; }
        TerminalView& current() const { return *tabs_[selected_].view; }

        // Adds a tab after the others and selects it, unless it is to stay behind.
        TerminalView& add(const TerminalProfile& profile, bool front = true);
        void setProfile(std::size_t index, const TerminalProfile& profile);
        // A line above the tab's terminal; empty: none.
        void setHeading(std::size_t index, const std::string& heading);
        void select(std::size_t index);
        // Removes a tab and its view, which ends its shell. Not the only one, and not from an event of that view.
        void remove(std::size_t index);

        // A tab was made: connect to its view.
        newui::Delegate<TerminalPanel, TerminalView&> onAdded;
        newui::Delegate<TerminalPanel, std::size_t> onCloseWanted;
        newui::Delegate<TerminalPanel> onNewWanted;
        newui::Delegate<TerminalPanel, const newui::Point&> onProfilesWanted;   // where a menu opens, on the screen

    private:
        struct Tab
        {
            TerminalView* view = nullptr;   // a child
            TerminalProfile profile;
            std::size_t number = 1;         // among those of its profile: "PowerShell 2"
            std::string heading;
        };

        std::size_t freeNumber(const std::string& name) const;
        void arrange();
        void refresh();

        static constexpr float kHeadingHeight = 22.0f;

        TerminalTabStrip* strip_ = nullptr;
        newui::Label* heading_ = nullptr;   // the selected tab's
        std::vector<Tab> tabs_;
        std::size_t selected_ = 0;
    };
}
