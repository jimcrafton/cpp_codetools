#include "ProfileTimeline.h"

#include "ProfileLayout.h"

#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>

#include <cmath>
#include <cstdio>

namespace codetools
{
    using profile::Profile;
    using Role = newui::UIColorRole;
    namespace paintwith = profilepaint;

    namespace
    {
        constexpr double kBarWidth = 2.0;
        constexpr double kLaneRoom = 3.0;      // above a lane's highest bar
        constexpr double kOutside = 0.3;       // how much is left of the color outside the selection
        constexpr double kShade = 0.18;
        constexpr double kRoom = 4.0;

        double inside(double value, double least, double most)
        {
            return value < least ? least : value > most ? most : value;
        }
    }

    ProfileTimeline::ProfileTimeline(ProfileModel& model) : model_(&model)
    {
        setName("profileTimeline");
        setVisible(true);
        setAcceptsFocus(true);
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(model.onChanged, [this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(onQueryContentSize, [this](newui::View&, newui::Size& size) {
            const float lanes = ready() ? static_cast<float>(model_->lanes().size()) : 0.0f;
            size = newui::Size(bounds().size().width, lanes * kLaneHeight + kAxisHeight);
            return newui::SyncReturn::Handled;
        });
        connect(onScrollOffsetChanged, [this](newui::View&, const newui::Point& offset) {
            if (scrolled_ != offset.y)
            {
                scrolled_ = offset.y;
                redraw();
            }
            return newui::SyncReturn::Handled;
        });
        connect(onMouseDown, [this](newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t) {
            tip_->hide();
            if (newui::RootView* root = rootView())
            {
                root->setFocusedSubView(this);
            }
            if ((buttons & newui::mbmLeftButton) != 0 && ready() && at.x >= kLabelWidth)
            {
                dragFrom_ = at.x;
                dragTo_ = at.x;
            }
            return newui::SyncReturn::Handled;
        });
        connect(onMouseMove, [this](newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t) {
            if (dragFrom_ && (buttons & newui::mbmLeftButton) == 0)
            {
                dragFrom_.reset();   // let go somewhere else
                redraw();
            }
            if (dragFrom_)
            {
                dragTo_ = at.x;
                redraw();
            }
            tip_->over(*this, at, tipAt(at));
            return newui::SyncReturn::Handled;
        });
        connect(onMouseUp, [this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            if (dragFrom_ && ready())
            {
                dragTo_ = at.x;
                const std::optional<Range> range = shownRange();
                const bool wide = std::fabs(dragTo_ - *dragFrom_) >= kShortestDrag;
                dragFrom_.reset();
                redraw();
                if (wide && range && range->to >= range->from + 1.0)
                {
                    model_->selectTime(static_cast<std::uint64_t>(range->from), static_cast<std::uint64_t>(std::ceil(range->to)));
                }
            }
            return newui::SyncReturn::Handled;
        });
        connect(onMouseLeft, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            tip_->hide();
            return newui::SyncReturn::Ignored;
        });
        connect(onKeyDown, [this](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            if (key != newui::vkEscape)
            {
                return newui::SyncReturn::Ignored;
            }
            if (dragFrom_)
            {
                dragFrom_.reset();   // only the drag
                redraw();
            }
            else
            {
                onEscape(*this);
            }
            return newui::SyncReturn::Handled;
        });
        refresh();
    }

    void ProfileTimeline::beforeDestruction()
    {
        tip_->hide();
        newui::SubView::beforeDestruction();
    }

    void ProfileTimeline::refresh()
    {
        if (model_ != nullptr && profile_ != model_->shown())
        {
            profile_ = model_->shown();
            dragFrom_.reset();
            onContentSizeChanged(*this);
        }
        redraw();
    }

    bool ProfileTimeline::ready() const
    {
        return model_ != nullptr && profile_ && !model_->lanes().empty() && profile::lengthOf(*profile_) != 0;
    }

    float ProfileTimeline::wantedHeight() const
    {
        const std::size_t lanes = ready() ? model_->lanes().size() : 0;
        return static_cast<float>(lanes < kMostLanes ? lanes : kMostLanes) * kLaneHeight + kAxisHeight;
    }

    double ProfileTimeline::lengthNs() const
    {
        return static_cast<double>(profile::lengthOf(*profile_));
    }

    double ProfileTimeline::plotWidth() const
    {
        const double width = bounds().size().width - kLabelWidth;
        return width > 1.0 ? width : 1.0;
    }

    float ProfileTimeline::lanesHeight() const
    {
        const float height = bounds().size().height - kAxisHeight;
        return height > 0.0f ? height : 0.0f;
    }

    double ProfileTimeline::timeAt(double x) const
    {
        return inside((x - kLabelWidth) / plotWidth(), 0.0, 1.0) * lengthNs();
    }

    double ProfileTimeline::xOf(double ns) const
    {
        return kLabelWidth + inside(ns / lengthNs(), 0.0, 1.0) * plotWidth();
    }

    std::uint64_t ProfileTimeline::exactness() const
    {
        return static_cast<std::uint64_t>(lengthNs() / plotWidth()) + 1;
    }

    std::optional<ProfileTimeline::Range> ProfileTimeline::shownRange() const
    {
        if (!ready())
        {
            return std::nullopt;
        }
        if (dragFrom_)
        {
            const double a = timeAt(*dragFrom_);
            const double b = timeAt(dragTo_);
            return a < b ? Range{ a, b } : Range{ b, a };
        }
        if (!model_->timeSelected())
        {
            return std::nullopt;
        }
        return Range{ inside(static_cast<double>(model_->selection().fromNs), 0.0, lengthNs()), inside(static_cast<double>(model_->selection().toNs), 0.0, lengthNs()) };
    }

    std::string ProfileTimeline::rangeText() const
    {
        const std::optional<Range> range = shownRange();
        if (!range)
        {
            return {};
        }
        const auto text = [this](double ns) { return timeText(static_cast<std::uint64_t>(ns), exactness()); };
        return text(range->from) + " to " + text(range->to) + " (" + text(range->to - range->from) + ")";
    }

    double ProfileTimeline::busy(const profile::Lane& lane, std::size_t from, std::size_t to) const
    {
        std::size_t samples = 0;
        for (std::size_t i = from; i < to && i < lane.counts.size(); ++i)
        {
            samples += lane.counts[i];
        }
        const double time = lengthNs() / static_cast<double>(lane.counts.size()) * static_cast<double>(to - from);
        return inside(static_cast<double>(samples) * static_cast<double>(profile_->sampleNs) / time, 0.0, 1.0);
    }

    std::string ProfileTimeline::tipAt(const newui::Point& at) const
    {
        if (!ready())
        {
            return {};
        }
        if (dragFrom_)
        {
            return rangeText();
        }
        const std::size_t lane = static_cast<std::size_t>((at.y + scrolled_) / kLaneHeight);
        if (at.y < 0.0f || at.y >= lanesHeight() || lane >= model_->lanes().size())
        {
            return {};
        }
        const profile::Lane& one = model_->lanes()[lane];
        const std::string thread = "Thread " + std::to_string(one.tid);
        if (at.x < kLabelWidth)
        {
            return thread + ": " + std::to_string(one.samples) + " samples in all of the recording";
        }
        const double time = timeAt(at.x);
        const std::size_t parts = one.counts.size();
        const std::size_t around = parts / 200;   // on each side: one alone has only a few samples
        const std::size_t last = static_cast<std::size_t>(time / lengthNs() * static_cast<double>(parts));
        const std::size_t part = last < parts ? last : parts - 1;
        const std::size_t from = part < around ? 0 : part - around;
        const std::size_t to = part + around + 1 < parts ? part + around + 1 : parts;
        char share[16];
        std::snprintf(share, sizeof(share), "%.0f%%", busy(one, from, to) * 100.0);
        return thread + " at " + timeText(static_cast<std::uint64_t>(time), exactness()) + ": " + share + " busy";
    }

    void ProfileTimeline::paint(BLContext& ctx)
    {
        if (!ready())
        {
            return;
        }
        const newui::Font font = newui::FontManager::uiFont(newui::ControlSize::Small);
        const double height = lanesHeight();
        const double right = kLabelWidth + plotWidth();
        const std::optional<Range> range = shownRange();
        const double from = range ? xOf(range->from) : kLabelWidth;
        const double to = range ? xOf(range->to) : right;
        const BLRgba32 bar = paintwith::colorOf(Role::SeriesColor1);
        const BLRgba32 outside = paintwith::mixed(bar, paintwith::colorOf(Role::WindowBackground), kOutside);
        ctx.save();
        ctx.save();
        ctx.clip_to_rect(BLRect(0.0, 0.0, bounds().size().width, height));
        if (range)
        {
            const BLRgba32 shade = paintwith::colorOf(Role::HighlightBackground);
            ctx.set_fill_style(BLRgba32(shade.r(), shade.g(), shade.b(), static_cast<std::uint32_t>(kShade * 255.0)));
            ctx.fill_rect(BLRect(from, 0.0, to - from, height));
        }
        for (std::size_t lane = 0; lane < model_->lanes().size(); ++lane)
        {
            const profile::Lane& one = model_->lanes()[lane];
            const std::size_t parts = one.counts.size();
            const double top = static_cast<double>(lane) * kLaneHeight - scrolled_;
            const double bottom = top + kLaneHeight - 1.0;
            if (bottom < 0.0 || top >= height)
            {
                continue;
            }
            paintwith::drawText(ctx, font, kRoom, top + (kLaneHeight - font.lineHeight()) * 0.5,
                                paintwith::fitted(font, "Thread " + std::to_string(one.tid), kLabelWidth - 2.0 * kRoom), paintwith::colorOf(Role::ControlText));
            ctx.set_fill_style(paintwith::colorOf(Role::ControlBorder));
            ctx.fill_rect(BLRect(kLabelWidth, bottom, plotWidth(), 1.0));
            // A bar for each few parts, or few bars for a part, as the width asks.
            std::size_t part = 0;
            for (double x = kLabelWidth; x < right; x += kBarWidth)
            {
                const double end = (x + kBarWidth - kLabelWidth) / plotWidth() * static_cast<double>(parts);
                const std::size_t last = end >= static_cast<double>(parts) ? parts : static_cast<std::size_t>(end);
                const std::size_t first = part < parts ? part : parts - 1;
                const double value = busy(one, first, last > first ? last : first + 1);
                if (value > 0.0)
                {
                    const double high = value * (kLaneHeight - 1.0 - kLaneRoom);
                    const double middle = x + kBarWidth * 0.5;
                    ctx.set_fill_style(middle >= from && middle <= to ? bar : outside);
                    ctx.fill_rect(BLRect(x, bottom - high, right - x < kBarWidth ? right - x : kBarWidth, high));
                }
                part = last;
            }
        }
        if (range)
        {
            ctx.set_fill_style(paintwith::colorOf(Role::ControlText));
            ctx.fill_rect(BLRect(from, 0.0, 1.0, height));
            ctx.fill_rect(BLRect(to - 1.0, 0.0, 1.0, height));
        }
        ctx.restore();
        paintAxis(ctx);
        ctx.restore();
    }

    void ProfileTimeline::paintAxis(BLContext& ctx) const
    {
        const newui::Font font = newui::FontManager::uiFont(newui::ControlSize::Small);
        const double top = lanesHeight();
        const double right = kLabelWidth + plotWidth();
        const std::uint64_t length = profile::lengthOf(*profile_);
        const std::uint64_t step = timeStep(length, plotWidth() / kMarkDistance);
        for (std::uint64_t at = 0;; at += step)
        {
            const std::string label = timeText(at, step);
            const double width = font.measureText(label).width;
            const double x = xOf(static_cast<double>(at));
            ctx.set_fill_style(paintwith::colorOf(Role::ControlBorder));
            ctx.fill_rect(BLRect(inside(x, kLabelWidth, right - 1.0), top, 1.0, 3.0));
            paintwith::drawText(ctx, font, inside(x - width * 0.5, kLabelWidth, right - width), top + 3.0, label, paintwith::colorOf(Role::MutedText));
            if (length - at < step)
            {
                return;
            }
        }
    }

    void ProfileTimeline::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        if (!ready())
        {
            return;
        }
        for (std::size_t i = 0; i < model_->lanes().size(); ++i)
        {
            newui::AutomationItem lane;
            lane.kind = "lane";
            lane.text = "Thread " + std::to_string(model_->lanes()[i].tid);
            lane.detail = std::to_string(model_->lanes()[i].samples);
            lane.bounds = newui::Rect(kLabelWidth, static_cast<float>(i) * kLaneHeight - scrolled_, static_cast<float>(plotWidth()), kLaneHeight);
            out.push_back(std::move(lane));
        }
        if (const std::optional<Range> range = shownRange())
        {
            newui::AutomationItem selected;
            selected.kind = "range";
            selected.text = rangeText();
            selected.bounds = newui::Rect(static_cast<float>(xOf(range->from)), 0.0f, static_cast<float>(xOf(range->to) - xOf(range->from)), lanesHeight());
            out.push_back(std::move(selected));
        }
    }
}
