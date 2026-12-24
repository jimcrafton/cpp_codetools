#include "TerminalFindBar.h"

#include <PaintUtils.h>

#include <newui/controls.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

namespace codetools
{
    namespace
    {
        constexpr std::uint32_t kHoverAlpha = 28;   // of 255
        constexpr std::uint32_t kOnAlpha = 70;

        BLRgba32 role(newui::UIColorRole which)
        {
            return newui::UIColorManager::colorFor(which).toBLRgba32();
        }
    }

    TerminalFindBar::TerminalFindBar()
    {
        setName("terminalFindBar");
        setVisible(false);
        setCursor(newui::Cursor(newui::CursorKind::Arrow));
        field_ = new newui::TextField();
        field_->setName("terminalFindText");
        field_->setVisible(true);
        addChild(field_);
        field_->setBounds(newui::Rect(4.0f, 4.0f, kFieldWidth, kHeight - 8.0f));
        connect(field_->model().onChanged, [this](newui::Model&) {
            onQueryChanged(*this);
            return newui::SyncReturn::Ignored;
        });
        connect(field_->onKeyPreview, [this](newui::TextField&, std::uint32_t keyMask, int, int, std::uint32_t key) {
            if (key == newui::vkEscape)
            {
                onCloseWanted(*this);
                return newui::SyncReturn::Handled;
            }
            if (key == newui::vkReturn || key == newui::vkUpArrow || key == newui::vkDownArrow)
            {
                onStep(*this, key == newui::vkReturn ? (keyMask & newui::kmShift) == 0 : key == newui::vkUpArrow);
                return newui::SyncReturn::Handled;
            }
            return newui::SyncReturn::Ignored;
        });
        onMouseMove.add([this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const std::optional<std::size_t> part = partAt(at);
            if (part != hovered_)
            {
                hovered_ = part;
                repaint();
            }
            return newui::SyncReturn::Handled;
        });
        onMouseLeft.add([this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            hovered_.reset();
            repaint();
            return newui::SyncReturn::Ignored;
        });
        onMouseDown.add([this](newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t) {
            const std::optional<std::size_t> part = partAt(at);
            if (!part || (buttons & newui::mbmLeftButton) == 0)
            {
                return newui::SyncReturn::Handled;   // not a press on the terminal below
            }
            if (static_cast<Part>(*part) == Part::Close)
            {
                onCloseWanted(*this);
                return newui::SyncReturn::Handled;
            }
            if (static_cast<Part>(*part) == Part::Case)
            {
                matchCase_ = !matchCase_;
                onQueryChanged(*this);
            }
            else
            {
                onStep(*this, static_cast<Part>(*part) == Part::Up);
            }
            if (newui::RootView* root = rootView())
            {
                root->setFocusedSubView(field_);   // the click took the keyboard from it
            }
            repaint();
            return newui::SyncReturn::Handled;
        });
    }

    std::wstring TerminalFindBar::query() const
    {
        return newui::toWideString(field_->text());
    }

    void TerminalFindBar::begin(const std::wstring& text)
    {
        if (!text.empty())
        {
            field_->setText(newui::fromWide(text));
        }
        if (newui::RootView* root = rootView())
        {
            root->setFocusedSubView(field_);
        }
        field_->selectAll();
    }

    void TerminalFindBar::setCount(const std::string& count)
    {
        count_ = count;
        repaint();
    }

    void TerminalFindBar::repaint()
    {
        newui::RootView* root = rootView();
        if (root != nullptr && isVisible())
        {
            root->markDirty();
        }
    }

    newui::Rect TerminalFindBar::boundsOf(std::size_t part) const
    {
        return newui::Rect(kWidth - 3.0f - kButton * static_cast<float>(kParts - part), 3.0f, kButton, kHeight - 6.0f);
    }

    newui::Rect TerminalFindBar::countBounds() const
    {
        const float left = kFieldWidth + 10.0f;
        return newui::Rect(left, 0.0f, boundsOf(0).left() - left - 2.0f, kHeight);
    }

    std::optional<std::size_t> TerminalFindBar::partAt(const newui::Point& at) const
    {
        for (std::size_t i = 0; i < kParts; ++i)
        {
            const newui::Rect r = boundsOf(i);
            if (at.x >= r.left() && at.x < r.left() + r.width() && at.y >= r.top() && at.y < r.top() + r.height())
            {
                return i;
            }
        }
        return std::nullopt;
    }

    void TerminalFindBar::paint(BLContext& ctx)
    {
        const newui::Size size = bounds().size();
        ctx.set_fill_style(role(newui::UIColorRole::TitleBackground));
        ctx.fill_rect(BLRect(0.0, 0.0, size.width, size.height));
        ctx.set_stroke_style(role(newui::UIColorRole::ControlBorder));
        ctx.set_stroke_width(1.0);
        ctx.stroke_rect(BLRect(0.5, 0.5, size.width - 1.0, size.height - 1.0));
        CodeToolsVsix::paintText(ctx, countBounds(), count_, newui::UIColorManager::colorFor(newui::UIColorRole::MutedText));
        for (std::size_t i = 0; i < kParts; ++i)
        {
            const newui::Rect r = boundsOf(i);
            const bool on = static_cast<Part>(i) == Part::Case && matchCase_;
            if (on || hovered_ == i)
            {
                const std::uint32_t color = role(on ? newui::UIColorRole::HighlightBackground : newui::UIColorRole::ControlText).value & 0xFFFFFFu;
                ctx.set_fill_style(BLRgba32(((on ? kOnAlpha : kHoverAlpha) << 24) | color));
                ctx.fill_rect(BLRect(r.left(), r.top(), r.width(), r.height()));
            }
            const double x = r.left() + r.width() / 2.0;
            const double y = r.top() + r.height() / 2.0;
            ctx.set_stroke_style(role(newui::UIColorRole::IconColor));
            ctx.set_stroke_width(1.3);
            switch (static_cast<Part>(i))
            {
            case Part::Case:
                CodeToolsVsix::paintText(ctx, newui::Rect(r.left() + 4.0f, r.top(), r.width() - 4.0f, r.height()), "Aa",
                                         newui::UIColorManager::colorFor(newui::UIColorRole::ControlText));
                break;
            case Part::Up:
                ctx.stroke_line(x - 4.0, y + 2.0, x, y - 2.0);
                ctx.stroke_line(x, y - 2.0, x + 4.0, y + 2.0);
                break;
            case Part::Down:
                ctx.stroke_line(x - 4.0, y - 2.0, x, y + 2.0);
                ctx.stroke_line(x, y + 2.0, x + 4.0, y - 2.0);
                break;
            case Part::Close:
                ctx.stroke_line(x - 3.5, y - 3.5, x + 3.5, y + 3.5);
                ctx.stroke_line(x - 3.5, y + 3.5, x + 3.5, y - 3.5);
                break;
            }
        }
    }

    void TerminalFindBar::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        newui::AutomationItem count;
        count.kind = "count";
        count.text = count_;
        count.bounds = countBounds();
        out.push_back(count);
        const char* const kinds[kParts] = {"case", "up", "down", "close"};
        for (std::size_t i = 0; i < kParts; ++i)
        {
            newui::AutomationItem item;
            item.kind = kinds[i];
            item.selected = static_cast<Part>(i) == Part::Case && matchCase_;
            item.bounds = boundsOf(i);
            out.push_back(item);
        }
    }
}
