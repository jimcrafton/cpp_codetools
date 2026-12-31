#include "UsageGraph.h"

#include "UsageText.h"

#include <newui/fontmanager.h>
#include <newui/uicolormanager.h>

#include <chrono>

namespace codetools
{
    using Role = newui::UIColorRole;
    using Clock = profile::Clock;
    using Entry = profile::UsageHistory::Entry;

    namespace
    {
        constexpr double kFillAlpha = 0.17;
        constexpr double kLineWidth = 1.5;
        constexpr double kRoom = 4.0;   // around texts

        BLRgba32 colorOf(Role role)
        {
            return newui::UIColorManager::colorFor(role).toBLRgba32();
        }

        void drawText(BLContext& ctx, const newui::Font& font, double x, double top, const std::string& text, Role role)
        {
            const BLFont* face = font.blFont();
            if (face != nullptr && face->is_valid())
            {
                ctx.set_fill_style(colorOf(role));
                newui::fillText(ctx, newui::pixelSnappedText(ctx, BLPoint(x, top + face->metrics().ascent)), *face, text);
            }
        }

        // Kept inside the plot, which ends at `right`.
        double placed(double x, double width, double right)
        {
            const double most = right - width;
            const double at = x > most ? most : x;
            return at < UsageGraph::kScaleWidth ? static_cast<double>(UsageGraph::kScaleWidth) : at;
        }
    }

    UsageGraph::UsageGraph(ProgramUsageModel& model, Value value, bool timeAxis) : model_(&model), value_(value), timeAxis_(timeAxis)
    {
        setVisible(true);
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(onMouseMove, [this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const float width = plotWidth();
            const float x = at.x - kScaleWidth;
            if (model_ != nullptr && !model_->empty() && width > 0.0f)
            {
                const double part = x < 0.0f ? 0.0 : x > width ? 1.0 : static_cast<double>(x) / width;
                const std::chrono::duration<double> range = model_->to() - model_->from();
                onPointer(*this, model_->from() + std::chrono::duration_cast<Clock::duration>(range * part));
            }
            return newui::SyncReturn::Handled;
        });
        connect(onMouseLeft, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            onPointer(*this, std::nullopt);
            return newui::SyncReturn::Handled;
        });
    }

    void UsageGraph::setCrosshair(std::optional<Clock::time_point> time)
    {
        if (crosshair_ != time)
        {
            crosshair_ = time;
            redraw();
        }
    }

    double UsageGraph::low(const Entry& entry) const
    {
        return value_ == Value::Cores ? entry.minCores : static_cast<double>(entry.minPrivateBytes);
    }

    double UsageGraph::high(const Entry& entry) const
    {
        return value_ == Value::Cores ? entry.maxCores : static_cast<double>(entry.maxPrivateBytes);
    }

    std::string UsageGraph::text(double value) const
    {
        return value_ == Value::Cores ? coresText(value) : bytesText(static_cast<std::uint64_t>(value));
    }

    std::string UsageGraph::rangeText(const Entry& entry) const
    {
        const std::string least = text(low(entry));
        const std::string most = text(high(entry));
        return least == most ? most : least + " to " + most;
    }

    std::string UsageGraph::crosshairText() const
    {
        const Entry* entry = crosshair_ && model_ != nullptr ? model_->history().nearest(*crosshair_) : nullptr;
        return entry != nullptr ? rangeText(*entry) : std::string();
    }

    double UsageGraph::top() const
    {
        if (value_ == Value::PrivateBytes)
        {
            return axisTop(static_cast<double>(model_->history().peakPrivateBytes()), kSmallestBytes);
        }
        double most = 0.0;
        for (const Entry& entry : model_->history().entries())
        {
            most = entry.maxCores > most ? entry.maxCores : most;
        }
        return axisTop(most, kSmallestCores);
    }

    float UsageGraph::plotHeight() const
    {
        const float height = bounds().size().height - (timeAxis_ ? kAxisHeight : 0.0f);
        return height > 0.0f ? height : 0.0f;
    }

    float UsageGraph::plotWidth() const
    {
        const float width = bounds().size().width - kScaleWidth;
        return width > 0.0f ? width : 0.0f;
    }

    double UsageGraph::xOf(Clock::time_point time) const
    {
        const std::chrono::duration<double> range = model_->to() - model_->from();
        const std::chrono::duration<double> since = time - model_->from();
        return kScaleWidth + since / range * plotWidth();
    }

    void UsageGraph::paint(BLContext& ctx)
    {
        const double width = plotWidth();
        const double height = plotHeight();
        if (model_ == nullptr || width < 1.0 || height < 1.0)
        {
            return;
        }
        ctx.save();
        ctx.set_fill_style(colorOf(Role::ControlBorder));
        ctx.fill_rect(BLRect(kScaleWidth, height - 1.0, width, 1.0));
        if (!model_->empty())
        {
            const double most = top();
            const auto yOf = [&](double value) { return height - 1.0 - value / most * (height - 2.0); };
            const std::vector<Entry> entries = model_->history().thinned(model_->from(), model_->to(), static_cast<std::size_t>(width));
            BLPath line;
            BLPath area;
            double x = 0.0;
            for (std::size_t i = 0; i < entries.size(); ++i)
            {
                const Entry& entry = entries[i];
                x = xOf(entry.from + (entry.to - entry.from) / 2);
                if (i == 0)
                {
                    line.move_to(x, yOf(high(entry)));
                    area.move_to(x, height - 1.0);
                }
                else
                {
                    line.line_to(x, yOf(high(entry)));
                }
                area.line_to(x, yOf(high(entry)));
                if (low(entry) < high(entry))
                {
                    line.line_to(x, yOf(low(entry)));
                }
            }
            area.line_to(x, height - 1.0);
            area.close();
            const BLRgba32 color = colorOf(value_ == Value::Cores ? Role::SeriesColor1 : Role::SeriesColor2);
            ctx.set_fill_style(BLRgba32(color.r(), color.g(), color.b(), static_cast<std::uint32_t>(kFillAlpha * 255.0)));
            ctx.fill_path(area);
            ctx.set_stroke_style(color);
            ctx.set_stroke_width(kLineWidth);
            ctx.stroke_path(line);
            drawText(ctx, newui::FontManager::uiFont(newui::ControlSize::Small), 0.0, 0.0,
                     text(most) + (value_ == Value::Cores ? (most == 1.0 ? " core" : " cores") : ""), Role::MutedText);
            if (timeAxis_)
            {
                paintAxis(ctx);
            }
            paintCrosshair(ctx);
        }
        ctx.restore();
    }

    void UsageGraph::paintAxis(BLContext& ctx) const
    {
        const double width = bounds().size().width;
        const newui::Font font = newui::FontManager::uiFont(newui::ControlSize::Small);
        const std::chrono::duration<double> range = model_->to() - model_->from();
        const std::chrono::seconds step = axisStep(range, plotWidth() / kMarkDistance);
        for (std::chrono::seconds at(0); at <= range; at += step)
        {
            const std::string label = durationText(at);
            const double textWidth = font.measureText(label).width;
            const double x = xOf(model_->from() + at);
            ctx.set_fill_style(colorOf(Role::ControlBorder));
            ctx.fill_rect(BLRect(placed(x, 1.0, width), plotHeight(), 1.0, 3.0));
            drawText(ctx, font, placed(x - textWidth / 2.0, textWidth, width), plotHeight() + 3.0, label, Role::MutedText);
        }
    }

    void UsageGraph::paintCrosshair(BLContext& ctx) const
    {
        const Entry* entry = crosshair_ ? model_->history().nearest(*crosshair_) : nullptr;
        if (entry == nullptr)
        {
            return;
        }
        const double width = bounds().size().width;
        const Clock::time_point middle = entry->from + (entry->to - entry->from) / 2;
        const double x = placed(xOf(middle), 1.0, width);
        ctx.set_fill_style(colorOf(Role::ControlText));
        ctx.fill_rect(BLRect(x, 0.0, 1.0, plotHeight()));

        const newui::Font font = newui::FontManager::uiFont(newui::ControlSize::Small, true);
        const auto boxed = [&](const std::string& label, double top) {
            const double textWidth = font.measureText(label).width;
            const double boxWidth = textWidth + 2.0 * kRoom;
            // Right of the line, or left of it where there is no room.
            const double left = placed(x + kRoom + boxWidth <= width ? x + kRoom : x - kRoom - boxWidth, boxWidth, width);
            ctx.set_fill_style(colorOf(Role::ControlBackground));
            ctx.fill_rect(BLRect(left, top, boxWidth, font.lineHeight()));
            drawText(ctx, font, left + kRoom, top, label, Role::ControlText);
        };
        boxed(rangeText(*entry) + (value_ == Value::Cores ? " cores" : ""), 0.0);
        if (timeAxis_)
        {
            boxed(durationText(std::chrono::duration_cast<std::chrono::seconds>(middle - model_->from())), plotHeight() + 2.0);
        }
    }

    void UsageGraph::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        newui::AutomationItem points;
        points.kind = "points";
        points.text = std::to_string(model_ != nullptr ? model_->size() : 0);
        points.bounds = newui::Rect(0.0f, 0.0f, bounds().size().width, plotHeight());
        out.push_back(points);
        if (const std::string value = crosshairText(); !value.empty())
        {
            newui::AutomationItem crosshair;
            crosshair.kind = "crosshair";
            crosshair.text = value;
            crosshair.bounds = points.bounds;
            out.push_back(crosshair);
        }
    }
}
