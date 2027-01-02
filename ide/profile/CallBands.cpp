#include "CallBands.h"

#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>

namespace codetools
{
    using profile::Profile;
    using Role = newui::UIColorRole;
    namespace paintwith = profilepaint;

    namespace
    {
        constexpr double kBoxShare = 0.4;    // of the width, for each side's boxes
        constexpr double kBarWidth = 10.0;
        constexpr double kStrip = 4.0;       // of the module's color, at the side of a box that its band leaves from
        constexpr double kGap = 6.0;
        constexpr double kRoom = 5.0;
        constexpr double kBandAlpha = 0.45;
        constexpr double kHeading = 18.0;

        double boxHeight()
        {
            return 2.0 * newui::FontManager::uiFont(newui::ControlSize::Small).lineHeight() + 4.0;
        }
    }

    CallBands::CallBands(ProfileModel& model) : model_(&model)
    {
        setName("profileBands");
        setVisible(true);
        setAcceptsFocus(true);
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(model.onChanged, [this](newui::Model&) {
            if (model_ != nullptr && shown_ != model_->picked())
            {
                shown_ = model_->picked();
                current_.reset();
            }
            redraw();
            return newui::SyncReturn::Ignored;
        });
        connect(onMouseDown, [this](newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t) {
            tip_->hide();
            if (newui::RootView* root = rootView())
            {
                root->setFocusedSubView(this);
            }
            const std::optional<Place> place = placeAt(at);
            if ((buttons & newui::mbmLeftButton) != 0 && place)
            {
                go(*place);
            }
            return newui::SyncReturn::Handled;
        });
        connect(onMouseMove, [this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const std::optional<Place> place = placeAt(at);
            tip_->over(*this, at, place ? tipOf(side(place->callee)[place->index], place->callee) : std::string());
            return newui::SyncReturn::Handled;
        });
        connect(onMouseLeft, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            tip_->hide();
            return newui::SyncReturn::Ignored;
        });
        connect(onKeyDown, [this](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            tip_->hide();
            switch (key)
            {
            case newui::vkLeftArrow:
            case newui::vkRightArrow:
            case newui::vkUpArrow:
            case newui::vkDownArrow:
                move(key);
                return newui::SyncReturn::Handled;
            case newui::vkReturn:
                if (current_)
                {
                    go(*current_);
                }
                return newui::SyncReturn::Handled;
            case newui::vkEscape:
                onEscape(*this);
                return newui::SyncReturn::Handled;
            default:
                return newui::SyncReturn::Ignored;
            }
        });
        connect(onGotFocus, [this](newui::View&) {
            redraw();
            return newui::SyncReturn::Ignored;
        });
        connect(onLostFocus, [this](newui::View&) {
            redraw();
            return newui::SyncReturn::Ignored;
        });
    }

    void CallBands::beforeDestruction()
    {
        tip_->hide();
        newui::SubView::beforeDestruction();
    }

    std::vector<BandNode> CallBands::side(bool callees) const
    {
        const profile::FunctionRow* row = model_ != nullptr && model_->picked() ? model_->rowOf(*model_->picked()) : nullptr;
        if (row == nullptr)
        {
            return {};
        }
        std::size_t itself = row->own;
        if (!callees)
        {
            std::size_t called = 0;
            for (const profile::Relation& relation : model_->callers())
            {
                called += relation.samples;
            }
            itself = row->total > called ? row->total - called : 0;
        }
        return bandsOf(callees ? model_->callees() : model_->callers(), itself, bounds().size().height - kHeading, boxHeight(), kGap);
    }

    double CallBands::boxWidth() const
    {
        return bounds().size().width * kBoxShare;
    }

    double CallBands::barLeft() const
    {
        return (bounds().size().width - kBarWidth) * 0.5;
    }

    newui::Rect CallBands::rectOf(const BandNode& node, bool callee) const
    {
        const double left = callee ? bounds().size().width - boxWidth() : 0.0;
        return newui::Rect(static_cast<float>(left), static_cast<float>(kHeading + node.top), static_cast<float>(boxWidth()), static_cast<float>(node.height));
    }

    std::string CallBands::nameOf(const BandNode& node, bool callee) const
    {
        switch (node.kind)
        {
        case BandNode::Kind::Rest: return std::to_string(node.others) + (node.others == 1 ? " other" : " others");
        case BandNode::Kind::Itself: return callee ? "its own code" : "no caller";
        default: return model_->nameOf(node.function);
        }
    }

    std::string CallBands::tipOf(const BandNode& node, bool callee) const
    {
        const std::string numbers = "\n" + model_->shareText(node.samples) + ", " + std::to_string(node.samples) + " samples";
        switch (node.kind)
        {
        case BandNode::Kind::Rest: return nameOf(node, callee) + " with less time: see Lists" + numbers;
        case BandNode::Kind::Itself: return (callee ? "In the function itself" : "Nothing called it here: a stack starts with it") + numbers;
        default: return nameOf(node, callee) + numbers + "\n" + model_->moduleOf(node.function);
        }
    }

    std::optional<CallBands::Place> CallBands::placeAt(const newui::Point& at) const
    {
        for (const bool callee : { false, true })
        {
            const std::vector<BandNode> nodes = side(callee);
            for (std::size_t i = 0; i < nodes.size(); ++i)
            {
                const newui::Rect rect = rectOf(nodes[i], callee);
                if (at.x >= rect.left() && at.x < rect.left() + rect.size().width && at.y >= rect.top() && at.y < rect.top() + rect.size().height)
                {
                    return Place{ callee, i };
                }
            }
        }
        return std::nullopt;
    }

    void CallBands::go(const Place& place)
    {
        const std::vector<BandNode> nodes = side(place.callee);
        if (place.index < nodes.size() && nodes[place.index].kind == BandNode::Kind::Function)
        {
            model_->pick(nodes[place.index].function);
        }
    }

    void CallBands::move(std::uint32_t key)
    {
        Place to = current_ ? *current_ : Place{ key == newui::vkRightArrow, 0 };
        if (current_ && key == newui::vkUpArrow)
        {
            to.index -= to.index == 0 ? 0 : 1;
        }
        else if (current_ && key == newui::vkDownArrow)
        {
            ++to.index;
        }
        else if (key == newui::vkLeftArrow || key == newui::vkRightArrow)
        {
            to.callee = key == newui::vkRightArrow;
        }
        const std::size_t count = side(to.callee).size();
        if (count != 0)
        {
            to.index = to.index < count ? to.index : count - 1;
            current_ = to;
            redraw();
        }
    }

    void CallBands::paintSide(BLContext& ctx, bool callees) const
    {
        const newui::Font font = newui::FontManager::uiFont(newui::ControlSize::Small);
        const std::vector<BandNode> nodes = side(callees);
        for (std::size_t i = 0; i < nodes.size(); ++i)
        {
            const BandNode& node = nodes[i];
            const bool function = node.kind == BandNode::Kind::Function;
            const std::size_t color = function ? model_->colorOf(node.function) : ProfileModel::kColors;
            const newui::Rect rect = rectOf(node, callees);
            const BLRgba32 strong = paintwith::moduleColor(color);

            const double boxEdge = callees ? rect.left() : rect.left() + rect.size().width;
            const double barEdge = callees ? barLeft() + kBarWidth : barLeft();
            const double middle = (boxEdge + barEdge) * 0.5;
            const double port = kHeading + node.portTop;
            BLPath band;
            band.move_to(boxEdge, rect.top());
            band.cubic_to(middle, rect.top(), middle, port, barEdge, port);
            band.line_to(barEdge, port + node.portHeight);
            band.cubic_to(middle, port + node.portHeight, middle, rect.top() + rect.size().height, boxEdge, rect.top() + rect.size().height);
            band.close();
            ctx.set_fill_style(BLRgba32(strong.r(), strong.g(), strong.b(), static_cast<std::uint32_t>(kBandAlpha * 255.0)));
            ctx.fill_path(band);

            ctx.set_fill_style(paintwith::moduleFill(color));
            ctx.fill_rect(BLRect(rect.left(), rect.top(), rect.size().width, rect.size().height));
            ctx.set_fill_style(strong);
            ctx.fill_rect(BLRect(callees ? rect.left() : boxEdge - kStrip, rect.top(), kStrip, rect.size().height));
            const double left = rect.left() + kRoom + (callees ? kStrip : 0.0);
            const double width = rect.size().width - kStrip - 2.0 * kRoom;
            const std::string name = nameOf(node, callees);
            const double top = rect.top() + (rect.size().height - 2.0 * font.lineHeight()) * 0.5;
            paintwith::drawText(ctx, font, left, top, paintwith::fitted(font, function ? shortName(name) : name, width), paintwith::colorOf(Role::ControlText));
            paintwith::drawText(ctx, font, left, top + font.lineHeight(), model_->shareText(node.samples), paintwith::colorOf(Role::ControlText));
            if (isFocused() && current_ && current_->callee == callees && current_->index == i)
            {
                ctx.set_stroke_style(paintwith::colorOf(Role::ControlText));
                ctx.set_stroke_width(2.0);
                ctx.stroke_rect(BLRect(rect.left() + 1.0, rect.top() + 1.0, rect.size().width - 2.0, rect.size().height - 2.0));
            }
        }
    }

    void CallBands::paint(BLContext& ctx)
    {
        const double height = bounds().size().height - kHeading;
        if (model_ == nullptr || !model_->numbers() || !model_->picked() || model_->rowOf(*model_->picked()) == nullptr || height <= 0.0)
        {
            return;
        }
        const newui::Font font = newui::FontManager::uiFont(newui::ControlSize::Small);
        ctx.save();
        const BLRgba32 muted = paintwith::colorOf(Role::MutedText);
        paintwith::drawText(ctx, font, 0.0, 0.0, "Called by", muted);
        paintwith::drawText(ctx, font, bounds().size().width - boxWidth(), 0.0, "Time goes to", muted);
        paintSide(ctx, false);
        paintSide(ctx, true);
        ctx.set_fill_style(paintwith::moduleColor(model_->colorOf(*model_->picked())));
        ctx.fill_rect(BLRect(barLeft(), kHeading, kBarWidth, height));
        ctx.restore();
    }

    void CallBands::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        for (const bool callee : { false, true })
        {
            for (const BandNode& node : side(callee))
            {
                newui::AutomationItem item;
                item.kind = callee ? "callee" : "caller";
                item.text = nameOf(node, callee);
                item.detail = model_->shareText(node.samples) + " " + std::to_string(node.samples);
                item.bounds = rectOf(node, callee);
                out.push_back(std::move(item));
            }
        }
    }
}
