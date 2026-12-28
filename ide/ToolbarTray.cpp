#include "ToolbarTray.h"

#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/layout.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/utils.h>
#include <newui/viewstyle.h>
#include <newui/win32/nativehandles.h>

// After newui: its windows.h defines max().
#include <HoverTooltip.h>

#include <chrono>
#include <stdexcept>
#include <utility>

namespace codetools
{
    ToolbarTray::ToolbarTray() : tooltip_(std::make_unique<CodeToolsVsix::HoverTooltip>())
    {
        setName("toolbarTray");
        setVisible(true);
        setClickTakesFocus(false);
        auto style = std::make_unique<newui::ViewStyle>();
        style->setBackgroundRole("ControlBackground");
        setStyle(std::move(style));
        setDesiredSize(newui::Size(0.0f, kButtonSize + 2.0f * kPadding));
        addMenu(*this);
    }

    ToolbarTray::~ToolbarTray() = default;

    newui::Toolbar& ToolbarTray::addToolbar(const std::string& id)
    {
        auto* toolbar = new newui::Toolbar();
        toolbar->setName(id);
        toolbar->setStyle(std::make_unique<newui::ViewStyle>());   // the tray's background shows
        toolbar->setDesiredSize(newui::Size(0.0f, kButtonSize));
        auto* overflow = new newui::ToolbarButton();
        overflow->setName(id + ".overflow");
        overflow->setAcceptsFocus(false);
        overflow->setIcon(kOverflowIcon);
        overflow->setVisible(false);
        connect(overflow->onClick, [this, toolbar](newui::Control&) {
            hideTooltip();
            // After the click: the menu runs its own loop.
            newui::RunLoop::current().post(this, [this, toolbar]() { onOverflowClicked(*this, *toolbar); });
            return newui::SyncReturn::Handled;
        });
        addTooltip(*overflow);
        addMenu(*toolbar);
        bands_.push_back(Band{ toolbar, overflow });
        addChild(toolbar);
        addChild(overflow);
        return *toolbar;
    }

    const ToolbarTray::Band& ToolbarTray::bandOf(const newui::Toolbar& toolbar) const
    {
        for (const Band& band : bands_)
        {
            if (band.toolbar == &toolbar)
            {
                return band;
            }
        }
        throw std::runtime_error("ToolbarTray::bandOf: " + toolbar.name() + " is not in the tray");
    }

    void ToolbarTray::setToolbarOrder(const std::vector<newui::Toolbar*>& order)
    {
        std::vector<Band> bands;
        for (const newui::Toolbar* toolbar : order)
        {
            bands.push_back(bandOf(*toolbar));
        }
        if (bands.size() != bands_.size())
        {
            throw std::runtime_error("ToolbarTray::setToolbarOrder: not every toolbar");
        }
        bands_ = std::move(bands);
        updateLayout();
    }

    newui::Point ToolbarTray::overflowMenuPoint(const newui::Toolbar& toolbar) const
    {
        newui::ToolbarButton& button = *bandOf(toolbar).overflow;
        return button.localToScreen(newui::Point(0.0f, button.bounds().size().height));
    }

    float ToolbarTray::textWidthOf(newui::ToolbarButton& button, const std::string& text)
    {
        newui::Font font = button.style().resolvedFont();
        if (font.blFont() == nullptr || !font.blFont()->is_valid())
        {
            return kButtonSize;
        }
        return static_cast<float>(newui::textWidth(*font.blFont(), text)) + kTextPadding;
    }

    void ToolbarTray::setButtonText(newui::ToolbarButton& button, const std::string& text)
    {
        if (button.text() == text)
        {
            return;
        }
        button.setText(text);
        const float width = text.empty() ? kButtonSize : button.iconSize() + newui::ToolbarButton::kIconGap + textWidthOf(button, text);
        button.setDesiredSize(newui::Size(width, kButtonSize));
        updateLayout();
    }

    newui::ToolbarButton& ToolbarTray::addButton(newui::Toolbar& toolbar, const std::string& name, const std::string& icon,
                                                 const std::string& text)
    {
        auto* button = new newui::ToolbarButton();
        button->setName(name);
        button->setAcceptsFocus(false);
        float width = kButtonSize;
        if (icon.empty())
        {
            button->setText(text);
            width = textWidthOf(*button, text);
        }
        else
        {
            button->setIcon(icon);
        }
        button->setDesiredSize(newui::Size(width, kButtonSize));
        addTooltip(*button);
        toolbar.addChild(button);
        updateLayout();
        return *button;
    }

    newui::DropDownList& ToolbarTray::addDropDown(newui::Toolbar& toolbar, const std::string& name, float width)
    {
        auto* list = new newui::DropDownList();
        list->setName(name);
        list->setClickTakesFocus(true);
        list->setDesiredSize(newui::Size(width, kButtonSize));
        auto params = std::make_unique<newui::FlexLayoutParams>();
        params->setCrossAxisAlignment(newui::CrossAxisAlignment::Center);
        list->setLayoutParams(std::move(params));
        addTooltip(*list);
        toolbar.addChild(list);
        auto* gap = new newui::SubView();
        gap->setVisible(true);
        gap->setDesiredSize(newui::Size(kDropDownGap, 0.0f));
        addMenu(*gap);
        toolbar.addChild(gap);
        updateLayout();
        return *list;
    }

    void ToolbarTray::addMenu(newui::SubView& item)
    {
        connect(item.onMouseDown, [this, &item](newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t) {
            if ((buttons & newui::mbmRightButton) == 0)
            {
                return newui::SyncReturn::Ignored;
            }
            // After the press: the menu runs its own loop.
            newui::RunLoop::current().post(this, [this, screen = item.localToScreen(at)]() { onMenuWanted(*this, screen); });
            return newui::SyncReturn::Handled;
        });
    }

    void ToolbarTray::addTooltip(newui::SubView& item)
    {
        addMenu(item);
        connect(item.onMouseEntered, [this, &item](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            startTooltip(item);
            return newui::SyncReturn::Ignored;
        });
        connect(item.onMouseLeft, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            hideTooltip();
            return newui::SyncReturn::Ignored;
        });
        connect(item.onMouseDown, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            hideTooltip();
            return newui::SyncReturn::Ignored;
        });
    }

    void ToolbarTray::addSeparator(newui::Toolbar& toolbar)
    {
        auto* separator = new newui::ToolbarSeparator();
        addMenu(*separator);
        toolbar.addChild(separator);
        updateLayout();
    }

    void ToolbarTray::setToolbarShown(newui::Toolbar& toolbar, bool shown)
    {
        if (toolbar.isVisible() != shown)
        {
            toolbar.setVisible(shown);
            bool any = false;
            for (const Band& band : bands_)
            {
                any = any || band.toolbar->isVisible();
            }
            setVisible(any);
            updateLayout();
        }
    }

    void ToolbarTray::showItem(newui::SubView& item, bool shown)
    {
        if (item.isVisible() != shown)
        {
            item.setVisible(shown);
        }
    }

    float ToolbarTray::fit(newui::Toolbar& toolbar, float room)
    {
        float width = 0.0f;
        bool fits = true;
        for (newui::SubView* child : toolbar.childViews())
        {
            fits = fits && width + child->desiredSize().width <= room;
            width += fits ? child->desiredSize().width : 0.0f;
            showItem(*child, fits);
        }
        return width;
    }

    float ToolbarTray::widthOf(const newui::Toolbar& toolbar)
    {
        float width = 0.0f;
        for (const newui::SubView* child : toolbar.childViews())
        {
            width += child->desiredSize().width;   // also those hidden for want of room
        }
        return width;
    }

    void ToolbarTray::updateLayout()
    {
        if (isDestroying() || arranging_)
        {
            return;   // the toolbars go before this does
        }
        newui::SubView::updateLayout();
        const float right = getClientBounds().size().width - kPadding;
        if (right <= kPadding)
        {
            return;   // not laid out yet
        }
        arranging_ = true;
        float x = kPadding;
        float y = kPadding;
        rows_ = 1;
        for (const Band& band : bands_)
        {
            newui::Toolbar* toolbar = band.toolbar;
            if (!toolbar->isVisible())
            {
                showItem(*band.overflow, false);
                continue;
            }
            float width = widthOf(*toolbar);
            if (x > kPadding && x + width > right)
            {
                x = kPadding;
                y += kButtonSize + kPadding;
                ++rows_;
            }
            const bool overflows = x + width > right;   // alone in its row
            width = fit(*toolbar, overflows ? right - x - kButtonSize : width);
            toolbar->setBounds(newui::Rect(x, y, width, kButtonSize));
            showItem(*band.overflow, overflows);
            if (overflows)
            {
                band.overflow->setBounds(newui::Rect(x + width, y, kButtonSize, kButtonSize));
                width += kButtonSize;
            }
            x += width + kToolbarGap;
        }
        arranging_ = false;
        const float height = y + kButtonSize + kPadding;
        if (height == desiredSize().height)
        {
            return;
        }
        setDesiredSize(newui::Size(0.0f, height));
        if (newui::RunLoop::current())
        {
            // The window lays its rows out again, not from inside its own pass.
            newui::RunLoop::current().post(this, [this]() {
                if (parent() != nullptr)
                {
                    parent()->updateLayout();
                    parent()->redraw();
                }
            });
        }
    }

    void ToolbarTray::startTooltip(newui::SubView& item)
    {
        hideTooltip();
        newui::RunLoop& loop = newui::RunLoop::current();
        if (!loop)
        {
            return;
        }
        tooltipTimer_ = loop.postDelayed(this, std::chrono::milliseconds(kTooltipDelayMs), [this, &item]() {
            tooltipTimer_ = newui::RunLoop::kInvalidTimerHandle;
            std::string text;
            onTooltipWanted.syncCallFirst(*this, item, text);
            if (!text.empty() && rootView() != nullptr)
            {
                const newui::Point at = item.localToScreen(newui::Point(0.0f, item.bounds().size().height + kTooltipGap));
                tooltip_->show(newui::win32::toHWND(rootView()->windowHandle()), static_cast<long>(at.x), static_cast<long>(at.y),
                              newui::utf8ToWide(text));
            }
            return true;   // once
        });
    }

    void ToolbarTray::hideTooltip()
    {
        if (tooltipTimer_ != newui::RunLoop::kInvalidTimerHandle)
        {
            newui::RunLoop::current().cancelDelayed(tooltipTimer_);
            tooltipTimer_ = newui::RunLoop::kInvalidTimerHandle;
        }
        tooltip_->hide();
    }

    void ToolbarTray::beforeDestruction()
    {
        bands_.clear();
        hideTooltip();
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        newui::SubView::beforeDestruction();
    }
}
