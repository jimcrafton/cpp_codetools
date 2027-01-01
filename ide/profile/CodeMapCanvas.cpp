#include "CodeMapCanvas.h"

#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/textfolding.h>

namespace codetools
{
    using profile::Profile;
    using Role = newui::UIColorRole;
    namespace paintwith = profilepaint;

    namespace
    {
        constexpr double kRoom = 4.0;       // around texts
        constexpr double kGap = 1.0;        // to the next box
        constexpr double kSwatch = 12.0;
        constexpr double kFolderPart = 0.12;
        constexpr double kFaint = 0.35;

        // The same color for the same part of the time, whatever else there is. Its strongest still leaves text readable in the dark theme.
        struct Step
        {
            double from;        // a part of the samples
            double strength;    // of the heat's color
            const char* text;
        };
        constexpr std::array<Step, 5> kSteps = { { { 0.0, 0.0, "none" }, { 0.0, 0.14, "<1%" }, { 0.01, 0.30, "1-3%" }, { 0.03, 0.46, "3-10%" }, { 0.10, 0.62, "10%+" } } };

        std::size_t stepOf(std::size_t samples, std::size_t all)
        {
            if (samples == 0 || all == 0)
            {
                return 0;
            }
            const double part = static_cast<double>(samples) / static_cast<double>(all);
            std::size_t step = 1;
            while (step + 1 < kSteps.size() && part >= kSteps[step + 1].from)
            {
                ++step;
            }
            return step;
        }

        BLRgba32 fillOf(std::size_t step)
        {
            return paintwith::mixed(newui::TextFoldingController::heatColor().toBLRgba32(), paintwith::colorOf(Role::ControlBackground), kSteps[step].strength);
        }

        bool isFolder(const MapBox& box)
        {
            return box.kind == MapBox::Kind::Folder || box.kind == MapBox::Kind::Closed;
        }
    }

    CodeMapCanvas::CodeMapCanvas(ProfileModel& model) : model_(&model)
    {
        setName("profileMap");
        setVisible(true);
        setAcceptsFocus(true);
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(model.onChanged, [this](newui::Model&) {
            redraw();
            return newui::SyncReturn::Ignored;
        });
        connect(onMouseDown, [this](newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t) {
            tip_->hide();
            if (newui::RootView* root = rootView())
            {
                root->setFocusedSubView(this);
            }
            filePressed_ = false;
            const std::optional<std::size_t> box = boxAt(at);
            if ((buttons & newui::mbmLeftButton) != 0 && box)
            {
                press(MapBox(boxes()[*box]));
            }
            return newui::SyncReturn::Handled;
        });
        connect(onMouseDblClick, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            if (filePressed_)   // not where a folder was until the first click
            {
                openFile();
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
    }

    void CodeMapCanvas::beforeDestruction()
    {
        tip_->hide();
        newui::SubView::beforeDestruction();
    }

    const std::vector<MapNode>& CodeMapCanvas::tree() const
    {
        const std::shared_ptr<const ProfileNumbers> numbers = model_ != nullptr ? model_->numbers() : nullptr;
        const std::shared_ptr<const std::vector<MapFile>> files = model_ != nullptr ? model_->mapFiles() : nullptr;
        if (numbers != numbers_ || files != files_)
        {
            numbers_ = numbers;
            files_ = files;
            tree_ = numbers && files ? mapTree(*files, numbers->files, model_->hideSystem()) : std::vector<MapNode>();
            boxesSize_ = newui::Size(-1.0f, -1.0f);
        }
        return tree_;
    }

    const std::vector<MapBox>& CodeMapCanvas::boxes() const
    {
        const std::vector<MapNode>& nodes = tree();
        const newui::Size size = bounds().size();
        if (size.width != boxesSize_.width || size.height != boxesSize_.height)
        {
            boxes_ = nodes.empty() ? std::vector<MapBox>() : mapBoxes(nodes, folderAt(nodes, zoom_), by_, size.width, size.height, kTitle, kEdge);
            boxesSize_ = size;
        }
        return boxes_;
    }

    void CodeMapCanvas::setSize(MapSize by)
    {
        by_ = by;
        boxesSize_ = newui::Size(-1.0f, -1.0f);
        redraw();
    }

    void CodeMapCanvas::zoomTo(const std::string& folder)
    {
        const std::vector<MapNode>& nodes = tree();
        if (nodes.empty())
        {
            return;
        }
        const std::size_t wanted = folder.empty() ? 0 : folderAt(nodes, folder);
        if (wanted != folderAt(nodes, zoom_))
        {
            back_.push_back(zoom_);
            zoom_ = wanted == 0 ? std::string() : nodes[wanted].path;
            boxesSize_ = newui::Size(-1.0f, -1.0f);
            redraw();
        }
    }

    void CodeMapCanvas::zoomBack()
    {
        if (!back_.empty())
        {
            zoom_ = back_.back();
            back_.pop_back();
            boxesSize_ = newui::Size(-1.0f, -1.0f);
            redraw();
        }
    }

    std::string CodeMapCanvas::nameOf(const MapBox& box) const
    {
        const MapNode& node = tree_[box.node];
        return box.kind == MapBox::Kind::Rest ? std::to_string(box.files) + " more" : box.depth == 0 ? node.path.empty() ? "All" : node.path : node.name;
    }

    std::string CodeMapCanvas::tipOf(const MapBox& box) const
    {
        const MapNode& node = tree_[box.node];
        const std::string lines = std::to_string(box.lines) + (box.lines == 1 ? " line" : " lines");
        const std::string own = model_->shareText(box.samples) + " in its own code (" + std::to_string(box.samples) + " samples)";
        if (box.kind == MapBox::Kind::Rest)
        {
            return std::to_string(box.files) + " more files, each too small to show here\n" + own + "\n" + lines;
        }
        if (isFolder(box))
        {
            return (node.path.empty() ? "All files" : node.path) + "\n" + own + "\n" + std::to_string(box.files) + (box.files == 1 ? " file, " : " files, ") + lines;
        }
        const MapFile& file = (*files_)[node.file];
        const std::vector<profile::GroupSamples>& costs = numbers_->files.files;
        const std::size_t total = file.file < costs.size() ? costs[file.file].total : 0;
        return file.path + "\n" + (total == 0 ? "No samples" : own + ", " + model_->shareText(total) + " with what it calls") + "\n" + lines;
    }

    std::string CodeMapCanvas::emptyText() const
    {
        return !files_ ? "Looking for the files..." : tree_.empty() ? "No source files are known" : "No file has samples in the selected time";
    }

    std::optional<std::size_t> CodeMapCanvas::boxAt(const newui::Point& at) const
    {
        if (model_ == nullptr)
        {
            return std::nullopt;
        }
        const std::vector<MapBox>& all = boxes();
        for (std::size_t i = all.size(); i-- > 0;)   // what is in a folder comes after it
        {
            if (at.x >= all[i].left && at.x < all[i].left + all[i].width && at.y >= all[i].top && at.y < all[i].top + all[i].height)
            {
                return i;
            }
        }
        return std::nullopt;
    }

    std::optional<std::size_t> CodeMapCanvas::currentBox() const
    {
        const std::vector<MapBox>& all = boxes();
        for (std::size_t i = 0; i < all.size(); ++i)
        {
            if (all[i].kind != MapBox::Kind::Rest && !current_.empty() && tree_[all[i].node].path == current_)
            {
                return i;
            }
        }
        return std::nullopt;
    }

    void CodeMapCanvas::goTo(const MapBox& box)
    {
        current_ = tree_[box.node].path;
        if (box.kind == MapBox::Kind::File)
        {
            model_->setFile((*files_)[tree_[box.node].file]);
        }
        redraw();
    }

    void CodeMapCanvas::press(const MapBox& box)
    {
        const std::size_t node = box.node;
        if (box.kind == MapBox::Kind::File)
        {
            filePressed_ = true;
            goTo(box);
        }
        else if (isFolder(box) && box.depth == 0)
        {
            zoomTo(tree_[tree_[node].parent].path);
        }
        else
        {
            current_ = tree_[node].path;
            zoomTo(current_);   // of the files without a box: the folder they are in
        }
    }

    void CodeMapCanvas::move(MapSide side)
    {
        const std::vector<MapBox>& all = boxes();
        const std::optional<std::size_t> from = currentBox();
        std::optional<std::size_t> to;
        if (from && all[*from].kind != MapBox::Kind::Folder)
        {
            to = boxBeside(all, *from, side);
        }
        else
        {
            for (std::size_t i = from.value_or(0); i < all.size() && !to; ++i)   // the first one that shows nothing in it, in that folder
            {
                to = all[i].kind == MapBox::Kind::File || all[i].kind == MapBox::Kind::Closed ? std::optional<std::size_t>(i) : std::nullopt;
            }
        }
        if (to)
        {
            goTo(MapBox(all[*to]));
        }
    }

    void CodeMapCanvas::openFile()
    {
        tip_->hide();
        const std::optional<std::size_t> at = currentBox();
        if (at && boxes()[*at].kind == MapBox::Kind::File)
        {
            onOpenFile(*this, MapFile((*files_)[tree_[boxes()[*at].node].file]));
        }
    }

    bool CodeMapCanvas::handleKey(std::uint32_t key)
    {
        if (key == newui::vkEscape)
        {
            onEscape(*this);
            return true;
        }
        if (model_ == nullptr || tree().empty())
        {
            return false;
        }
        const std::optional<std::size_t> at = currentBox();
        switch (key)
        {
        case newui::vkLeftArrow: move(MapSide::Left); return true;
        case newui::vkRightArrow: move(MapSide::Right); return true;
        case newui::vkUpArrow: move(MapSide::Above); return true;
        case newui::vkDownArrow: move(MapSide::Below); return true;
        case newui::vkBackSpace: zoomBack(); return true;
        case newui::vkHome: zoomTo(""); return true;
        case newui::vkReturn:
            if (at && isFolder(boxes()[*at]))
            {
                zoomTo(current_);
            }
            else
            {
                openFile();
            }
            return true;
        case newui::vkSpaceBar:
            if (at)
            {
                const MapNode& node = tree_[boxes()[*at].node];
                zoomTo(node.children.empty() ? tree_[node.parent].path : node.path);
            }
            return true;
        default: return false;
        }
    }

    void CodeMapCanvas::paint(BLContext& ctx)
    {
        if (model_ == nullptr || !model_->numbers())
        {
            return;
        }
        const newui::Font font = newui::FontManager::uiFont(newui::ControlSize::Small);
        const double line = font.lineHeight();
        const BLRgba32 under = paintwith::colorOf(Role::ControlBackground);
        const BLRgba32 text = paintwith::colorOf(Role::ControlText);
        const BLRgba32 muted = paintwith::colorOf(Role::MutedText);
        const BLRgba32 folder = paintwith::mixed(muted, under, kFolderPart);
        const BLRgba32 edge = paintwith::mixed(muted, under, kFaint);
        std::array<BLRgba32, kSteps.size()> fills;   // asking the theme for each box takes longer than drawing them all
        for (std::size_t i = 0; i < fills.size(); ++i)
        {
            fills[i] = fillOf(i);
        }
        const std::size_t samples = model_->numbers()->totals.samples;
        const std::vector<MapBox>& all = boxes();
        ctx.save();
        ctx.set_fill_style(under);
        ctx.fill_rect(BLRect(0.0, 0.0, bounds().size().width, bounds().size().height));
        if (all.empty())
        {
            paintwith::drawText(ctx, font, 2.0 * kRoom, 2.0 * kRoom, emptyText(), muted);
        }
        const std::optional<std::size_t> current = currentBox();
        const std::string chosen = model_->file() ? model_->file()->path : std::string();
        std::optional<std::size_t> outlined;
        for (std::size_t i = 0; i < all.size(); ++i)
        {
            const MapBox& box = all[i];
            const bool open = box.kind == MapBox::Kind::Folder;
            const double width = box.width > 3.0 * kGap ? box.width - kGap : box.width;
            const double height = box.height > 3.0 * kGap ? box.height - kGap : box.height;
            const BLRect rect(box.left, box.top, width, height);
            ctx.set_fill_style(edge);
            ctx.fill_rect(rect);
            ctx.set_fill_style(open ? folder : fills[stepOf(box.samples, samples)]);
            ctx.fill_rect(BLRect(box.left + 0.5, box.top + 0.5, width - 1.0, height - 1.0));
            if (!chosen.empty() && box.kind == MapBox::Kind::File && tree_[box.node].path == chosen)
            {
                outlined = i;
            }
            const double roomFor = open ? kTitle : height;
            if (width < 6.0 * kRoom || roomFor < line)
            {
                continue;
            }
            const std::string name = nameOf(box);
            const std::string share = box.samples == 0 ? std::string() : model_->shareText(box.samples);
            const double wide = width - 2.0 * kRoom;
            const double top = roomFor < line + kRoom ? box.top + (roomFor - line) * 0.5 : box.top + (open ? (kTitle - line) * 0.5 : kRoom * 0.5);
            const bool twoLines = !open && !share.empty() && height >= 2.0 * line + kRoom;
            const bool beside = !twoLines && !share.empty() && font.measureText(name + "  " + share).width <= wide;
            const std::string shown = beside ? name + "  " + share : paintwith::fitted(font, name, wide);
            if (shown.empty())
            {
                continue;
            }
            paintwith::drawText(ctx, font, box.left + kRoom, top, shown, text);
            if (twoLines && font.measureText(share).width <= wide)
            {
                paintwith::drawText(ctx, font, box.left + kRoom, top + line, share, text);
            }
        }
        const auto outline = [&](const MapBox& box, double thick) {
            ctx.set_stroke_style(text);
            ctx.set_stroke_width(thick);
            ctx.stroke_rect(BLRect(box.left + thick * 0.5, box.top + thick * 0.5, box.width - thick, box.height - thick));
        };
        if (outlined)
        {
            outline(all[*outlined], 2.0);
        }
        if (current && isFocused() && current != outlined)
        {
            outline(all[*current], 1.0);
        }
        ctx.restore();
    }

    void CodeMapCanvas::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        if (model_ == nullptr || !isVisible())
        {
            return;
        }
        const std::string chosen = model_->file() ? model_->file()->path : std::string();
        for (const MapBox& box : boxes())
        {
            newui::AutomationItem item;
            item.kind = box.kind == MapBox::Kind::File ? "file" : box.kind == MapBox::Kind::Folder ? "folder" : box.kind == MapBox::Kind::Closed ? "closed" : "rest";
            item.text = nameOf(box);
            item.detail = model_->shareText(box.samples) + " " + std::to_string(box.lines) + " lines";
            item.selected = box.kind == MapBox::Kind::File && tree_[box.node].path == chosen;
            item.bounds = newui::Rect(static_cast<float>(box.left), static_cast<float>(box.top), static_cast<float>(box.width), static_cast<float>(box.height));
            out.push_back(std::move(item));
        }
    }

    CodeMapLegend::CodeMapLegend(ProfileModel& model) : model_(&model)
    {
        setName("profileMapLegend");
        setVisible(true);
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(model.onChanged, [this](newui::Model&) {
            redraw();
            return newui::SyncReturn::Ignored;
        });
        connect(onMouseMove, [this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const std::string elsewhere = elsewhereText();
            tip_->over(*this, at, "The darker, the more of the time went to a file's own code" + (elsewhere.empty() ? "" : "\n" + elsewhere + ", so it isn't on the map"));
            return newui::SyncReturn::Ignored;
        });
        connect(onMouseLeft, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            tip_->hide();
            return newui::SyncReturn::Ignored;
        });
    }

    void CodeMapLegend::beforeDestruction()
    {
        tip_->hide();
        newui::SubView::beforeDestruction();
    }

    std::string CodeMapLegend::elsewhereText() const
    {
        const std::size_t elsewhere = model_ != nullptr && model_->numbers() ? model_->numbers()->files.elsewhere : 0;
        return elsewhere == 0 ? std::string() : model_->shareText(elsewhere) + " has no source file";
    }

    void CodeMapLegend::paint(BLContext& ctx)
    {
        const newui::Font font = newui::FontManager::uiFont(newui::ControlSize::Small);
        const double height = bounds().size().height;
        const double right = bounds().size().width;
        const double top = (height - font.lineHeight()) * 0.5;
        const BLRgba32 muted = paintwith::colorOf(Role::MutedText);
        double x = kRoom;
        ctx.save();
        for (std::size_t i = 0; i < kSteps.size(); ++i)
        {
            const double width = font.measureText(kSteps[i].text).width;
            if (x + kSwatch + kRoom + width > right)
            {
                break;
            }
            const BLRect swatch(x, (height - kSwatch) * 0.5, kSwatch, kSwatch);
            ctx.set_fill_style(paintwith::mixed(muted, paintwith::colorOf(Role::ControlBackground), kFaint));
            ctx.fill_rect(swatch);
            ctx.set_fill_style(fillOf(i));
            ctx.fill_rect(BLRect(swatch.x + 1.0, swatch.y + 1.0, kSwatch - 2.0, kSwatch - 2.0));
            x += kSwatch + kRoom;
            paintwith::drawText(ctx, font, x, top, kSteps[i].text, muted);
            x += width + 3.0 * kRoom;
        }
        const std::string elsewhere = elsewhereText();
        if (x + font.measureText(elsewhere).width + kRoom <= right)
        {
            paintwith::drawText(ctx, font, x, top, elsewhere, muted);   // else the tooltip says it
        }
        ctx.restore();
    }

    void CodeMapLegend::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        newui::AutomationItem item;
        item.kind = "elsewhere";
        item.text = elsewhereText();
        item.bounds = newui::Rect(0.0f, 0.0f, bounds().size().width, bounds().size().height);
        if (!item.text.empty())
        {
            out.push_back(std::move(item));
        }
    }
}
