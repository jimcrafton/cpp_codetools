#include "TerminalPanel.h"

#include "TerminalTabStrip.h"
#include "TerminalView.h"

#include <newui/controls.h>

#include <stdexcept>

namespace codetools
{
    TerminalPanel::TerminalPanel()
    {
        setName("terminalPanel");
        setVisible(true);
        strip_ = new TerminalTabStrip();
        addChild(strip_);
        heading_ = new newui::Label();
        heading_->setName("terminalHeading");
        heading_->setTextAlignment(newui::TextAlignment::Left);
        heading_->setTextRole("MutedText");
        heading_->setVisible(false);
        addChild(heading_);
        connect(strip_->onSelect, [this](TerminalTabStrip&, std::size_t index) {
            select(index);
            current().takeFocus();
            return newui::SyncReturn::Handled;
        });
        connect(strip_->onClose, [this](TerminalTabStrip&, std::size_t index) {
            onCloseWanted(*this, index);
            return newui::SyncReturn::Handled;
        });
        connect(strip_->onNew, [this](TerminalTabStrip&) {
            onNewWanted(*this);
            return newui::SyncReturn::Handled;
        });
        connect(strip_->onProfiles, [this](TerminalTabStrip&, const newui::Point& at) {
            onProfilesWanted(*this, at);
            return newui::SyncReturn::Handled;
        });
        onSizeChanged.add([this](newui::View&, const newui::Size&) {
            arrange();
            return newui::SyncReturn::Ignored;
        });
    }

    std::size_t TerminalPanel::indexOf(const TerminalView* view) const
    {
        for (std::size_t i = 0; i < tabs_.size(); ++i)
        {
            if (tabs_[i].view == view)
            {
                return i;
            }
        }
        return npos;
    }

    std::size_t TerminalPanel::freeNumber(const std::string& name) const
    {
        for (std::size_t number = 1;; ++number)
        {
            bool taken = false;
            for (const Tab& tab : tabs_)
            {
                taken = taken || (tab.profile.name == name && tab.number == number);
            }
            if (!taken)
            {
                return number;
            }
        }
    }

    TerminalView& TerminalPanel::add(const TerminalProfile& profile, bool front)
    {
        auto* view = new TerminalView();
        tabs_.push_back({view, profile, freeNumber(profile.name), {}});
        addChild(view);
        arrange();
        connect(view->onSwitchTab, [this](TerminalView&, bool next) {
            const std::size_t step = next ? 1 : tabs_.size() - 1;
            select((selected_ + step) % tabs_.size());
            current().takeFocus();
            return newui::SyncReturn::Handled;
        });
        onAdded(*this, *view);
        select(front ? tabs_.size() - 1 : selected_);
        return *view;
    }

    void TerminalPanel::setProfile(std::size_t index, const TerminalProfile& profile)
    {
        if (tabs_[index].profile.name != profile.name)
        {
            tabs_[index].number = freeNumber(profile.name);
        }
        tabs_[index].profile = profile;
        refresh();
    }

    void TerminalPanel::setHeading(std::size_t index, const std::string& heading)
    {
        tabs_[index].heading = heading;
        arrange();
        refresh();
    }

    void TerminalPanel::select(std::size_t index)
    {
        if (index >= tabs_.size())
        {
            throw std::runtime_error("TerminalPanel::select: no such tab");
        }
        selected_ = index;
        refresh();
    }

    void TerminalPanel::remove(std::size_t index)
    {
        if (index >= tabs_.size() || tabs_.size() == 1)
        {
            throw std::runtime_error("TerminalPanel::remove: no such tab, or the only one");
        }
        TerminalView* view = tabs_[index].view;
        tabs_.erase(tabs_.begin() + static_cast<std::ptrdiff_t>(index));
        if (selected_ > index || selected_ == tabs_.size())
        {
            --selected_;
        }
        refresh();
        removeChild(view);
        view->free();
    }

    void TerminalPanel::arrange()
    {
        const newui::Size size = bounds().size();
        strip_->setBounds(newui::Rect(0.0f, 0.0f, size.width, TerminalTabStrip::kHeight));
        heading_->setBounds(newui::Rect(4.0f, TerminalTabStrip::kHeight, size.width > 8.0f ? size.width - 8.0f : 0.0f, kHeadingHeight));
        for (const Tab& tab : tabs_)
        {
            const float top = TerminalTabStrip::kHeight + (tab.heading.empty() ? 0.0f : kHeadingHeight);
            tab.view->setBounds(newui::Rect(0.0f, top, size.width, size.height > top ? size.height - top : 0.0f));
        }
    }

    void TerminalPanel::refresh()
    {
        std::vector<std::string> labels;
        for (std::size_t i = 0; i < tabs_.size(); ++i)
        {
            const Tab& tab = tabs_[i];
            labels.push_back(tab.number > 1 ? tab.profile.name + " " + std::to_string(tab.number) : tab.profile.name);
            tab.view->setVisible(i == selected_);
            tab.view->setName(i == selected_ ? "terminalView" : "terminalViewBehind");   // GUI tests look for the one in view
        }
        strip_->setTabs(std::move(labels), selected_);
        heading_->setText(tabs_[selected_].heading);
        heading_->setVisible(!tabs_[selected_].heading.empty());
    }
}
