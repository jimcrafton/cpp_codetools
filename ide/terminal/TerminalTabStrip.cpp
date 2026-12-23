#include "TerminalTabStrip.h"

#include <PaintUtils.h>

#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/uicolormanager.h>

namespace codetools
{
    namespace
    {
        constexpr std::uint32_t kHoverAlpha = 28;   // of 255

        BLRgba32 role(newui::UIColorRole which)
        {
            return newui::UIColorManager::colorFor(which).toBLRgba32();
        }

        bool contains(const newui::Rect& r, const newui::Point& p)
        {
            return p.x >= r.left() && p.x < r.left() + r.width() && p.y >= r.top() && p.y < r.top() + r.height();
        }
    }

    TerminalTabStrip::TerminalTabStrip()
    {
        setName("terminalTabs");
        setVisible(true);
        onMouseDown.add(this, &TerminalTabStrip::handleMouseDown);
        onMouseMove.add(this, &TerminalTabStrip::handleMouseMove);
        onMouseLeft.add([this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            hover(std::nullopt);
            return newui::SyncReturn::Ignored;
        });
    }

    void TerminalTabStrip::setTabs(std::vector<std::string> labels, std::size_t selected)
    {
        labels_ = std::move(labels);
        selected_ = selected;
        hovered_.reset();
        if (newui::RootView* root = rootView())
        {
            root->markDirty();
        }
    }

    std::vector<TerminalTabStrip::Part> TerminalTabStrip::parts() const
    {
        std::vector<Part> out;
        const float room = bounds().size().width - 2.0f * kButton;
        float x = 0.0f;
        if (!labels_.empty() && room > 0.0f)
        {
            float width = room / static_cast<float>(labels_.size());
            width = width > kMaxTab ? kMaxTab : (width < kMinTab ? kMinTab : width);
            std::size_t fitting = static_cast<std::size_t>(room / width + 0.01f);
            fitting = fitting == 0 ? 1 : fitting;
            // Too many to show: a run of them that ends with the selected one, or the first ones.
            const std::size_t first = selected_ >= fitting ? selected_ + 1 - fitting : 0;
            for (std::size_t i = first; i < labels_.size() && i < first + fitting; ++i)
            {
                out.push_back({Part::Kind::Tab, i, newui::Rect(x, 0.0f, width, kHeight)});
                out.push_back({Part::Kind::Close, i, newui::Rect(x + width - kClose - 2.0f, 3.0f, kClose, kHeight - 6.0f)});
                x += width;
            }
        }
        out.push_back({Part::Kind::New, 0, newui::Rect(x, 0.0f, kButton, kHeight)});
        out.push_back({Part::Kind::Profiles, 0, newui::Rect(x + kButton, 0.0f, kButton, kHeight)});
        return out;
    }

    std::optional<TerminalTabStrip::Part> TerminalTabStrip::partAt(const newui::Point& at) const
    {
        std::optional<Part> found;
        for (const Part& part : parts())
        {
            if (contains(part.bounds, at))
            {
                found = part;   // the last: a close button lies on its tab
            }
        }
        return found;
    }

    void TerminalTabStrip::hover(const std::optional<Part>& part)
    {
        const bool same = part.has_value() == hovered_.has_value() &&
                          (!part || (part->kind == hovered_->kind && part->index == hovered_->index));
        if (same)
        {
            return;
        }
        hovered_ = part;
        if (newui::RootView* root = rootView())
        {
            root->markDirty();
        }
    }

    newui::SyncReturn TerminalTabStrip::handleMouseMove(newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t)
    {
        hover(partAt(at));
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn TerminalTabStrip::handleMouseDown(newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t)
    {
        const std::optional<Part> part = partAt(at);
        if (!part)
        {
            return newui::SyncReturn::Ignored;
        }
        const bool onTab = part->kind == Part::Kind::Tab || part->kind == Part::Kind::Close;
        if ((buttons & newui::mbmMiddleButton) != 0 && onTab)
        {
            onClose(*this, part->index);
            return newui::SyncReturn::Handled;
        }
        if ((buttons & newui::mbmLeftButton) == 0)
        {
            return newui::SyncReturn::Ignored;
        }
        switch (part->kind)
        {
        case Part::Kind::Tab:
            onSelect(*this, part->index);
            break;
        case Part::Kind::Close:
            onClose(*this, part->index);
            break;
        case Part::Kind::New:
            onNew(*this);
            break;
        case Part::Kind::Profiles:
            onProfiles(*this, localToScreen(newui::Point(part->bounds.left(), kHeight)));
            break;
        }
        return newui::SyncReturn::Handled;
    }

    void TerminalTabStrip::paint(BLContext& ctx)
    {
        const newui::Size size = bounds().size();
        ctx.set_fill_style(role(newui::UIColorRole::TitleBackground));
        ctx.fill_rect(BLRect(0.0, 0.0, size.width, size.height));
        for (const Part& part : parts())
        {
            const newui::Rect& r = part.bounds;
            const bool selected = part.kind == Part::Kind::Tab && part.index == selected_;
            const bool hovered = hovered_ && hovered_->kind == part.kind && hovered_->index == part.index;
            if (selected)
            {
                ctx.set_fill_style(role(newui::UIColorRole::ControlBackground));
                ctx.fill_rect(BLRect(r.left(), r.top(), r.width(), r.height()));
                ctx.set_fill_style(role(newui::UIColorRole::HighlightBackground));
                ctx.fill_rect(BLRect(r.left(), r.top() + r.height() - 2.0, r.width(), 2.0));
            }
            else if (hovered)
            {
                ctx.set_fill_style(BLRgba32((kHoverAlpha << 24) | (role(newui::UIColorRole::ControlText).value & 0xFFFFFFu)));
                ctx.fill_rect(BLRect(r.left(), r.top(), r.width(), r.height()));
            }
            if (part.kind == Part::Kind::Tab)
            {
                const newui::Color text = newui::UIColorManager::colorFor(selected ? newui::UIColorRole::ControlText : newui::UIColorRole::MutedText);
                CodeToolsVsix::paintText(ctx, newui::Rect(r.left() + 8.0f, r.top(), r.width() - kClose - 12.0f, r.height()), labels_[part.index], text);
                continue;
            }
            const double x = r.left() + r.width() / 2.0;
            const double y = r.top() + r.height() / 2.0;
            ctx.set_stroke_style(role(newui::UIColorRole::IconColor));
            ctx.set_stroke_width(1.3);
            if (part.kind == Part::Kind::Close)
            {
                ctx.stroke_line(x - 3.5, y - 3.5, x + 3.5, y + 3.5);
                ctx.stroke_line(x - 3.5, y + 3.5, x + 3.5, y - 3.5);
            }
            else if (part.kind == Part::Kind::New)
            {
                ctx.stroke_line(x - 5.0, y, x + 5.0, y);
                ctx.stroke_line(x, y - 5.0, x, y + 5.0);
            }
            else
            {
                ctx.stroke_line(x - 4.0, y - 2.0, x, y + 2.0);
                ctx.stroke_line(x, y + 2.0, x + 4.0, y - 2.0);
            }
        }
    }

    void TerminalTabStrip::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        for (const Part& part : parts())
        {
            newui::AutomationItem item;
            const bool onTab = part.kind == Part::Kind::Tab || part.kind == Part::Kind::Close;
            item.kind = part.kind == Part::Kind::Tab ? "tab" : part.kind == Part::Kind::Close ? "close" : part.kind == Part::Kind::New ? "new" : "profiles";
            item.text = onTab ? labels_[part.index] : std::string();
            item.selected = part.kind == Part::Kind::Tab && part.index == selected_;
            item.bounds = part.bounds;
            out.push_back(item);
        }
    }
}
