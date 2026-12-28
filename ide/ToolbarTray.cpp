#include "ToolbarTray.h"

#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/utils.h>
#include <newui/viewstyle.h>
#include <newui/win32/nativehandles.h>

// After newui: its windows.h defines max().
#include <HoverTooltip.h>

#include <chrono>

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
    }

    ToolbarTray::~ToolbarTray() = default;

    newui::Toolbar& ToolbarTray::addToolbar(const std::string& id)
    {
        auto* toolbar = new newui::Toolbar();
        toolbar->setName(id);
        toolbar->setStyle(std::make_unique<newui::ViewStyle>());   // the tray's background shows
        toolbar->setDesiredSize(newui::Size(0.0f, kButtonSize));
        toolbars_.push_back(toolbar);
        addChild(toolbar);
        return *toolbar;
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
            newui::Font font = button->style().resolvedFont();
            if (font.blFont() != nullptr && font.blFont()->is_valid())
            {
                width = static_cast<float>(newui::textWidth(*font.blFont(), text)) + kTextPadding;
            }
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
        toolbar.addChild(gap);
        updateLayout();
        return *list;
    }

    void ToolbarTray::addTooltip(newui::SubView& item)
    {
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
        toolbar.addChild(new newui::ToolbarSeparator());
        updateLayout();
    }

    void ToolbarTray::setToolbarShown(newui::Toolbar& toolbar, bool shown)
    {
        if (toolbar.isVisible() != shown)
        {
            toolbar.setVisible(shown);
            updateLayout();
        }
    }

    float ToolbarTray::widthOf(const newui::Toolbar& toolbar)
    {
        float width = 0.0f;
        for (const newui::SubView* child : toolbar.childViews())
        {
            width += child->isVisible() ? child->desiredSize().width : 0.0f;
        }
        return width;
    }

    void ToolbarTray::updateLayout()
    {
        if (isDestroying())
        {
            return;   // the toolbars go before this does
        }
        newui::SubView::updateLayout();
        const float right = getClientBounds().size().width - kPadding;
        if (right <= kPadding)
        {
            return;   // not laid out yet
        }
        float x = kPadding;
        float y = kPadding;
        rows_ = 1;
        for (newui::Toolbar* toolbar : toolbars_)
        {
            if (!toolbar->isVisible())
            {
                continue;
            }
            const float width = widthOf(*toolbar);
            if (x > kPadding && x + width > right)
            {
                x = kPadding;
                y += kButtonSize + kPadding;
                ++rows_;
            }
            toolbar->setBounds(newui::Rect(x, y, width, kButtonSize));
            x += width + kToolbarGap;
        }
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
        toolbars_.clear();
        hideTooltip();
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        newui::SubView::beforeDestruction();
    }
}
