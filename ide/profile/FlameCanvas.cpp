#include "FlameCanvas.h"

#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/runloop.h>

namespace codetools
{
    using profile::Profile;
    using Role = newui::UIColorRole;
    namespace paintwith = profilepaint;

    namespace
    {
        constexpr double kStrip = 3.0;       // of the module's color, below the text
        constexpr double kRoom = 4.0;        // around texts
        constexpr double kGapFrom = 3.0;     // a box as wide as this has a gap to the next one
        constexpr double kSwatch = 10.0;
        constexpr double kFaint = 0.35;
    }

    FlameCanvas::FlameCanvas(ProfileModel& model) : model_(&model)
    {
        setName("profileFlame");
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
            size = newui::Size(bounds().size().width, static_cast<float>(rows_) * kRowHeight);
            return newui::SyncReturn::Handled;
        });
        connect(onScrollOffsetChanged, [this](newui::View&, const newui::Point& offset) {
            if (scrolled_ != offset.y)
            {
                scrolled_ = offset.y;
                tip_->hide();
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
            const std::optional<std::size_t> box = boxAt(at);
            if ((buttons & newui::mbmLeftButton) != 0 && box)
            {
                const FlameBox hit = boxes()[*box];
                goTo(*box);
                zoomTo(hit.node);
            }
            return newui::SyncReturn::Handled;
        });
        connect(onMouseDblClick, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            if (current_ != Profile::kNone)   // set by the first click
            {
                open();
            }
            return newui::SyncReturn::Handled;
        });
        connect(onMouseMove, [this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const std::optional<std::size_t> box = boxAt(at);
            tip_->over(*this, at, box ? tipOf(boxes()[*box]) : std::string());
            return newui::SyncReturn::Handled;
        });
        connect(onMouseLeft, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            tip_->hide();
            return newui::SyncReturn::Ignored;
        });
        connect(onKeyDown, [this](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            tip_->hide();
            return handleKey(key) ? newui::SyncReturn::Handled : newui::SyncReturn::Ignored;
        });
        connect(onGotFocus, [this](newui::View&) {
            redraw();
            return newui::SyncReturn::Ignored;
        });
        connect(onLostFocus, [this](newui::View&) {
            redraw();
            return newui::SyncReturn::Ignored;
        });
        refresh();
    }

    void FlameCanvas::beforeDestruction()
    {
        tip_->hide();
        newui::SubView::beforeDestruction();
    }

    void FlameCanvas::refresh()
    {
        if (model_ == nullptr || model_->numbers() == numbers_)
        {
            redraw();   // another function is picked or searched for
            return;
        }
        const std::shared_ptr<const ProfileNumbers> before = std::move(numbers_);
        numbers_ = model_->numbers();
        if (!before || !numbers_ || before->tree != numbers_->tree)
        {
            zoom_ = Profile::kNone;
            current_ = Profile::kNone;
            back_.clear();
        }
        else if (zoom_ != Profile::kNone && numbers_->totals.total[zoom_] == 0)
        {
            zoom_ = Profile::kNone;   // nothing of it in this part of the time
        }
        changed();
    }

    void FlameCanvas::changed()
    {
        boxesWidth_ = -1.0;
        const std::vector<FlameBox> nominal = numbers_ ? flameBoxes(*numbers_, zoom_, kNominalWidth) : std::vector<FlameBox>();
        rows_ = nominal.empty() ? 0 : nominal.back().row + 1;
        onContentSizeChanged(*this);
        redraw();
    }

    const std::vector<FlameBox>& FlameCanvas::boxes() const
    {
        const double width = bounds().size().width;
        if (boxesWidth_ != width)
        {
            boxes_ = numbers_ ? flameBoxes(*numbers_, zoom_, width) : std::vector<FlameBox>();
            boxesWidth_ = width;
        }
        return boxes_;
    }

    void FlameCanvas::zoomTo(std::uint32_t node)
    {
        if (node != zoom_ && numbers_ && (node == Profile::kNone || (node < numbers_->totals.total.size() && numbers_->totals.total[node] != 0)))
        {
            back_.push_back(zoom_);
            zoom_ = node;
            changed();
        }
    }

    void FlameCanvas::zoomBack()
    {
        while (!back_.empty())
        {
            const std::uint32_t node = back_.back();
            back_.pop_back();
            if (node == Profile::kNone || numbers_->totals.total[node] != 0)
            {
                zoom_ = node;
                changed();
                return;
            }
        }
    }

    std::uint32_t FlameCanvas::functionOf(const FlameBox& box) const
    {
        return box.node == Profile::kNone ? Profile::kNone : numbers_->tree->nodes()[box.node].function;
    }

    std::string FlameCanvas::nameOf(const FlameBox& box) const
    {
        return box.merged != 0 ? std::to_string(box.merged) + " more" : box.node == Profile::kNone ? "All" : model_->nameOf(functionOf(box));
    }

    std::string FlameCanvas::tipOf(const FlameBox& box) const
    {
        const std::string numbers = model_->shareText(box.samples) + ", " + std::to_string(box.samples) + " samples";
        if (box.merged != 0)
        {
            return std::to_string(box.merged) + " more calls, each too short to show here\n" + numbers;
        }
        if (box.node == Profile::kNone)
        {
            return "Everything that is selected\n" + numbers;
        }
        const std::string place = model_->placeText(functionOf(box));
        return nameOf(box) + "\n" + numbers + "\n" + model_->moduleOf(functionOf(box)) + (place.empty() ? "" : ", " + place);
    }

    std::optional<std::size_t> FlameCanvas::boxAt(const newui::Point& at) const
    {
        const float y = at.y + scrolled_;
        if (model_ == nullptr || at.y < 0.0f || y < 0.0f)
        {
            return std::nullopt;
        }
        const std::size_t row = static_cast<std::size_t>(y / kRowHeight);
        const std::vector<FlameBox>& all = boxes();
        for (std::size_t i = 0; i < all.size() && all[i].row <= row; ++i)
        {
            if (all[i].row == row && at.x >= all[i].left && at.x < all[i].left + all[i].width)
            {
                return i;
            }
        }
        return std::nullopt;
    }

    std::optional<std::size_t> FlameCanvas::currentBox() const
    {
        const std::vector<FlameBox>& all = boxes();
        const std::optional<std::uint32_t> picked = model_ != nullptr ? model_->picked() : std::nullopt;
        std::optional<std::size_t> found;
        std::size_t most = 0;
        for (std::size_t i = 0; i < all.size(); ++i)
        {
            if (all[i].merged != 0)
            {
                continue;
            }
            const bool ofPicked = all[i].node != Profile::kNone && picked == functionOf(all[i]);
            if (all[i].node == current_ && (ofPicked || current_ == Profile::kNone) && (current_ != Profile::kNone || !found))
            {
                if (current_ != Profile::kNone)
                {
                    return i;
                }
                found = i;   // the top, unless the picked function has a box
            }
            else if (ofPicked && all[i].samples > most)
            {
                most = all[i].samples;
                found = i;
            }
        }
        return found;
    }

    void FlameCanvas::goTo(std::size_t box)
    {
        const FlameBox to = boxes()[box];
        current_ = to.node;
        const float top = static_cast<float>(to.row) * kRowHeight;
        onRequestScrollIntoView(*this, newui::Rect(0.0f, top, 1.0f, kRowHeight));
        if (to.node != Profile::kNone)
        {
            model_->pick(functionOf(to));
        }
        redraw();
    }

    void FlameCanvas::moveSideways(bool right)
    {
        const std::optional<std::size_t> at = currentBox();
        const std::vector<FlameBox>& all = boxes();
        for (std::size_t i = at ? *at : all.size(); at && (right ? i + 1 < all.size() : i > 0);)
        {
            i = right ? i + 1 : i - 1;
            if (all[i].row != all[*at].row)
            {
                return;
            }
            if (all[i].merged == 0)
            {
                goTo(i);
                return;
            }
        }
    }

    void FlameCanvas::moveUp()
    {
        const std::optional<std::size_t> at = currentBox();
        if (!at || boxes()[*at].node == Profile::kNone)
        {
            return;
        }
        const std::uint32_t caller = numbers_->tree->nodes()[boxes()[*at].node].caller;
        for (std::size_t i = 0; i < *at; ++i)
        {
            if (boxes()[i].node == caller && boxes()[i].merged == 0)
            {
                goTo(i);
                return;
            }
        }
    }

    void FlameCanvas::moveDown()
    {
        const std::optional<std::size_t> at = currentBox();
        const std::vector<FlameBox>& all = boxes();
        for (std::size_t i = at ? *at + 1 : all.size(); i < all.size() && all[i].row <= all[*at].row + 1; ++i)
        {
            if (all[i].merged == 0 && numbers_->tree->nodes()[all[i].node].caller == all[*at].node)
            {
                goTo(i);   // the hottest one
                return;
            }
        }
    }

    void FlameCanvas::open()
    {
        tip_->hide();
        const std::optional<std::size_t> at = currentBox();
        if (at && boxes()[*at].node != Profile::kNone)
        {
            onOpenSource(*this, functionOf(boxes()[*at]));
        }
    }

    bool FlameCanvas::handleKey(std::uint32_t key)
    {
        if (model_ == nullptr || !numbers_)
        {
            return false;
        }
        switch (key)
        {
        case newui::vkLeftArrow: moveSideways(false); return true;
        case newui::vkRightArrow: moveSideways(true); return true;
        case newui::vkUpArrow: moveUp(); return true;
        case newui::vkDownArrow: moveDown(); return true;
        case newui::vkBackSpace: zoomBack(); return true;
        case newui::vkHome: zoomTo(Profile::kNone); return true;
        case newui::vkReturn: open(); return true;
        case newui::vkEscape: onEscape(*this); return true;
        case newui::vkSpaceBar:
            if (const std::optional<std::size_t> at = currentBox())
            {
                zoomTo(boxes()[*at].node);
            }
            return true;
        default: return false;
        }
    }

    void FlameCanvas::paint(BLContext& ctx)
    {
        if (model_ == nullptr || !numbers_)
        {
            return;
        }
        const newui::Font font = newui::FontManager::uiFont(newui::ControlSize::Small);
        const double height = bounds().size().height;
        const double textTop = (kRowHeight - 1.0 - kStrip - font.lineHeight()) * 0.5;
        const BLRgba32 under = paintwith::colorOf(Role::ControlBackground);
        const std::optional<std::uint32_t> picked = model_->picked();
        const std::optional<std::size_t> current = isFocused() ? currentBox() : std::nullopt;
        const std::vector<FlameBox>& all = boxes();
        ctx.save();
        for (std::size_t i = 0; i < all.size(); ++i)
        {
            const FlameBox& box = all[i];
            const double top = static_cast<double>(box.row) * kRowHeight - scrolled_;
            if (top + kRowHeight <= 0.0)
            {
                continue;
            }
            if (top >= height)
            {
                break;   // by row
            }
            const double width = box.width >= kGapFrom ? box.width - 1.0 : box.width;
            const double boxHeight = kRowHeight - 1.0;
            const bool whole = box.node == Profile::kNone || box.merged != 0;
            const std::size_t color = whole ? ProfileModel::kColors : model_->colorOf(functionOf(box));
            const bool faint = !whole && !model_->found(functionOf(box));
            const BLRgba32 fill = paintwith::moduleFill(color);
            const BLRgba32 strip = paintwith::moduleColor(color);
            ctx.set_fill_style(faint ? paintwith::mixed(fill, under, kFaint) : fill);
            ctx.fill_rect(BLRect(box.left, top, width, boxHeight));
            ctx.set_fill_style(faint ? paintwith::mixed(strip, under, kFaint) : strip);
            ctx.fill_rect(BLRect(box.left, top + boxHeight - kStrip, width, kStrip));
            const std::string name = nameOf(box);
            std::string text = paintwith::fitted(font, whole ? name : shortName(name), width - 2.0 * kRoom);
            if (const std::string withShare = shortName(name) + "  " + model_->shareText(box.samples);
                !whole && font.measureText(withShare).width <= width - 2.0 * kRoom)
            {
                text = withShare;
            }
            paintwith::drawText(ctx, font, box.left + kRoom, top + textTop, text, paintwith::colorOf(faint ? Role::DisabledText : Role::ControlText));
            const bool ofPicked = !whole && picked == functionOf(box);
            if ((ofPicked || current == i) && width >= kGapFrom)
            {
                const double line = current == i ? 2.0 : 1.0;
                ctx.set_stroke_style(paintwith::colorOf(Role::ControlText));
                ctx.set_stroke_width(line);
                ctx.stroke_rect(BLRect(box.left + line * 0.5, top + line * 0.5, width - line, boxHeight - line));
            }
        }
        ctx.restore();
    }

    void FlameCanvas::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        if (model_ == nullptr || !numbers_)
        {
            return;
        }
        for (const FlameBox& box : boxes())
        {
            newui::AutomationItem item;
            item.kind = box.merged != 0 ? "merged" : box.node == Profile::kNone ? "all" : "box";
            item.text = nameOf(box);
            item.detail = model_->shareText(box.samples) + " " + std::to_string(box.samples);
            item.selected = box.merged == 0 && box.node != Profile::kNone && model_->picked() == functionOf(box);
            item.muted = item.kind == "box" && !model_->found(functionOf(box));
            item.bounds = newui::Rect(static_cast<float>(box.left), static_cast<float>(box.row) * kRowHeight - scrolled_, static_cast<float>(box.width), kRowHeight);
            out.push_back(std::move(item));
        }
    }

    ProfileLegend::ProfileLegend(ProfileModel& model) : model_(&model)
    {
        setName("profileLegend");
        setVisible(true);
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(model.onChanged, [this](newui::Model&) {
            redraw();
            return newui::SyncReturn::Ignored;
        });
    }

    void ProfileLegend::paint(BLContext& ctx)
    {
        if (model_ == nullptr)
        {
            return;
        }
        const newui::Font font = newui::FontManager::uiFont(newui::ControlSize::Small);
        const double height = bounds().size().height;
        const double right = bounds().size().width;
        double x = kRoom;
        ctx.save();
        for (const ProfileModel::Colored& one : model_->legend())
        {
            const double width = font.measureText(one.module).width;
            const std::string text = paintwith::fitted(font, one.module, right - x - kSwatch - kRoom);
            if (text.empty())
            {
                break;
            }
            ctx.set_fill_style(paintwith::moduleColor(one.color));
            ctx.fill_rect(BLRect(x, (height - kSwatch) * 0.5, kSwatch, kSwatch));
            x += kSwatch + kRoom;
            paintwith::drawText(ctx, font, x, (height - font.lineHeight()) * 0.5, text, paintwith::colorOf(Role::MutedText));
            x += width + 3.0 * kRoom;
        }
        ctx.restore();
    }

    void ProfileLegend::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        for (const ProfileModel::Colored& one : model_ != nullptr ? model_->legend() : std::vector<ProfileModel::Colored>())
        {
            newui::AutomationItem item;
            item.kind = "module";
            item.text = one.module;
            item.detail = std::to_string(one.color);
            item.bounds = newui::Rect(0.0f, 0.0f, bounds().size().width, bounds().size().height);
            out.push_back(std::move(item));
        }
    }
}
