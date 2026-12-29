#include "QuickPickView.h"

#include "QuickPickModel.h"

#include <CompletionController.h>
#include <ExplorerModel.h>
#include <PaintUtils.h>

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/items.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <stdexcept>

namespace codetools
{
    namespace
    {
        BLRgba32 role(newui::UIColorRole which, std::uint32_t alpha = 255)
        {
            const BLRgba32 color = newui::UIColorManager::colorFor(which).toBLRgba32();
            return BLRgba32(color.r(), color.g(), color.b(), alpha);
        }

        constexpr std::uint32_t kMarkAlpha = 90;
        constexpr std::size_t kWheelRows = 3;
    }

    QuickPickList::QuickPickList(QuickPickModel& model) : model_(model)
    {
        setName("quickPickList");
        setVisible(true);
        connect(onMouseDown, [this](newui::View&, const newui::Point& point, std::uint32_t, std::uint32_t) {
            if (const std::optional<std::size_t> row = rowAt(point))
            {
                model_.select(*row);
                onChosen(*this, *row);
            }
            return newui::SyncReturn::Handled;   // the text box keeps the keyboard
        });
        connect(onMouseWheel, [this](newui::View&, const newui::Point&, float delta) {
            const std::size_t count = model_.rows().size();
            const std::size_t most = count > visibleRows() ? count - visibleRows() : 0;
            if (delta > 0.0f)
            {
                first_ = first_ > kWheelRows ? first_ - kWheelRows : 0;
            }
            else
            {
                first_ = first_ + kWheelRows < most ? first_ + kWheelRows : most;
            }
            redraw();
            return newui::SyncReturn::Handled;
        });
    }

    float QuickPickList::rowHeight() const
    {
        return kRowHeight.toPixelsY(displayMetrics());
    }

    std::size_t QuickPickList::visibleRows() const
    {
        const std::size_t rows = static_cast<std::size_t>(bounds().size().height / rowHeight());
        return rows > 0 ? rows : 1;
    }

    std::optional<std::size_t> QuickPickList::rowAt(const newui::Point& point) const
    {
        if (point.y < 0.0f)
        {
            return std::nullopt;
        }
        const std::size_t row = first_ + static_cast<std::size_t>(point.y / rowHeight());
        return row < model_.rows().size() ? std::optional<std::size_t>(row) : std::nullopt;
    }

    void QuickPickList::refresh()
    {
        const std::optional<std::size_t> selected = model_.selected();
        const std::optional<std::size_t> item = selected ? std::optional<std::size_t>(model_.rows()[*selected].item) : std::nullopt;
        if (item && item == selectedItem_ && query_ == model_.query() && *selected != selectedRow_)
        {
            // Rows came in above it: it stays where it is on the screen.
            const std::size_t above = selectedRow_ >= first_ ? selectedRow_ - first_ : 0;
            first_ = *selected > above ? *selected - above : 0;
        }
        else if (!selected)
        {
            first_ = 0;
        }
        else if (item != selectedItem_ || query_ != model_.query())
        {
            const std::size_t rows = visibleRows();
            if (*selected < first_)
            {
                first_ = *selected;
            }
            else if (*selected >= first_ + rows)
            {
                first_ = *selected + 1 - rows;
            }
        }
        selectedItem_ = item;
        selectedRow_ = selected ? *selected : 0;
        query_ = model_.query();
        redraw();
    }

    std::string QuickPickList::iconOf(std::size_t row) const
    {
        const QuickPickItem& item = *model_.item(row);
        if (item.kind != "file")
        {
            return CodeToolsVsix::CompletionList::iconFor(item.kind);
        }
        CodeToolsVsix::ExplorerNode node;
        node.kind = CodeToolsVsix::ExplorerNode::Kind::File;
        node.text = item.text.substr(item.nameAt);
        node.path = item.file;
        const CodeToolsVsix::ExplorerIcon icon = CodeToolsVsix::explorerIconFor(node);
        return icon.empty() ? std::string() : CodeToolsVsix::explorerIconPath(icon, newui::UIColorManager::isDarkMode());
    }

    void QuickPickList::paint(BLContext& ctx)
    {
        const newui::Size size = bounds().size();
        newui::Font shown = newui::FontManager::getSystemFont(newui::SystemUIFont::Message);
        BLFont* font = shown.blFont();
        if (size.width <= 0.0f || size.height <= 0.0f || font == nullptr || !font->is_valid())
        {
            return;
        }
        const newui::DisplayMetrics metrics = displayMetrics();
        const double height = rowHeight();
        const double inset = kInset.toPixelsX(metrics);
        const float iconSize = kIconSize.toPixelsX(metrics);
        const BLFontMetrics& face = font->metrics();
        const std::vector<QuickPickModel::Row>& rows = model_.rows();
        ctx.save();
        ctx.clip_to_rect(BLRect(0.0, 0.0, size.width, size.height));
        for (std::size_t i = first_; i < rows.size(); ++i)
        {
            const double top = static_cast<double>(i - first_) * height;
            if (top >= size.height)
            {
                break;
            }
            const QuickPickItem& item = *model_.item(i);
            const bool selected = model_.selected() == i;
            if (selected)
            {
                ctx.set_fill_style(role(newui::UIColorRole::HighlightBackground));
                ctx.fill_rect(BLRect(0.0, top, size.width, height));
            }
            const BLRgba32 color = role(selected ? newui::UIColorRole::HighlightText : newui::UIColorRole::ControlText);
            const BLRgba32 muted = selected ? color : role(newui::UIColorRole::MutedText);
            if (const std::string icon = iconOf(i); !icon.empty())
            {
                newui::Item::paintItemIcon(ctx, inset, top + height * 0.5, icon, iconSize, 0.0f);
            }
            const double left = inset * 2.0 + iconSize;
            const double baseline = top + (height - face.ascent - face.descent) * 0.5 + face.ascent;
            const double detailWidth = item.detail.empty() ? 0.0 : CodeToolsVsix::measureTextWidth(*font, item.detail);
            const double detailLeft = size.width - inset - detailWidth;
            const double room = detailLeft - (detailWidth > 0.0 ? inset * 2.0 : 0.0) - left;
            const std::string text = CodeToolsVsix::truncateWithEllipsis(*font, item.text, room > 0.0 ? room : 0.0);
            const std::size_t whole = text == item.text ? text.size() : text.size() > 3 ? text.size() - 3 : 0;
            ctx.set_fill_style(selected ? BLRgba32(color.r(), color.g(), color.b(), kMarkAlpha)
                                        : role(newui::UIColorRole::HighlightBackground, kMarkAlpha));
            for (const auto& mark : rows[i].marks)
            {
                if (mark.first + mark.second <= whole)
                {
                    const double from = CodeToolsVsix::measureTextWidth(*font, text.substr(0, mark.first));
                    const double to = CodeToolsVsix::measureTextWidth(*font, text.substr(0, mark.first + mark.second));
                    ctx.fill_rect(BLRect(left + from, top + 3.0, to - from, height - 6.0));
                }
            }
            const std::size_t before = item.nameAt < text.size() ? item.nameAt : text.size();
            ctx.set_fill_style(muted);
            newui::fillText(ctx, BLPoint(left, baseline), *font, text.substr(0, before));
            if (room > 0.0)
            {
                newui::fillText(ctx, BLPoint(detailLeft, baseline), *font, item.detail);
            }
            ctx.set_fill_style(color);
            newui::fillText(ctx, BLPoint(left + CodeToolsVsix::measureTextWidth(*font, text.substr(0, before)), baseline), *font, text.substr(before));
        }
        // How far down it is, when there is more than fits.
        const std::size_t shownRows = visibleRows();
        if (rows.size() > shownRows)
        {
            const double barHeight = size.height * static_cast<double>(shownRows) / static_cast<double>(rows.size());
            const double barTop = size.height * static_cast<double>(first_) / static_cast<double>(rows.size());
            ctx.set_fill_style(role(newui::UIColorRole::MutedText, kMarkAlpha));
            ctx.fill_rect(BLRect(size.width - 3.0, barTop, 3.0, barHeight > 8.0 ? barHeight : 8.0));
        }
        ctx.restore();
    }

    void QuickPickList::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        const float height = rowHeight();
        for (std::size_t i = first_; i < model_.rows().size() && i < first_ + visibleRows(); ++i)
        {
            const QuickPickItem& row = *model_.item(i);
            newui::AutomationItem item;
            item.kind = row.kind;
            item.text = row.text;
            item.detail = row.detail;
            item.selected = model_.selected() == i;
            item.bounds = newui::Rect(0.0f, static_cast<float>(i - first_) * height, bounds().size().width, height);
            out.push_back(std::move(item));
        }
    }

    QuickPickView::QuickPickView(QuickPickModel& model) : model_(model)
    {
        setName("quickPick");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("quickpick"));
        if (content == nullptr)
        {
            throw std::runtime_error("QuickPickView: quickpick.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        field_ = findView<newui::TextField>("quickPickText");
        note_ = findView<newui::Label>("quickPickNote");
        auto* place = findView<newui::SubView>("quickPickRows");
        if (field_ == nullptr || note_ == nullptr || place == nullptr)
        {
            throw std::runtime_error("QuickPickView: quickpick.newui lacks quickPickText, quickPickNote or quickPickRows");
        }
        list_ = new QuickPickList(model);
        list_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        place->addChild(list_);
        field_->setPlaceholder(model.placeholder());

        connect(model.onChanged, [this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(field_->model().onChanged, [this](newui::Model&) {
            model_.setQuery(newui::utf16ToUtf8(field_->text()));
            return newui::SyncReturn::Ignored;
        });
        // Before the field's own keys: Up and Down would move its caret.
        connect(field_->onKeyPreview, [this](newui::TextField&, std::uint32_t keyMask, int, int, std::uint32_t key) { return handleKey(keyMask, key); });
        connect(list_->onChosen, [this](QuickPickList&, std::size_t) {
            onPicked(*this);
            return newui::SyncReturn::Handled;
        });
        refresh();
    }

    void QuickPickView::takeFocus()
    {
        if (newui::RootView* root = rootView())
        {
            root->setFocusedSubView(field_);
        }
    }

    newui::SyncReturn QuickPickView::handleKey(std::uint32_t keyMask, std::uint32_t key)
    {
        const long page = static_cast<long>(QuickPickList::kVisibleRows) - 1;
        switch (key)
        {
        case newui::vkEscape: onCancelled(*this); return newui::SyncReturn::Handled;
        case newui::vkReturn: onPicked(*this); return newui::SyncReturn::Handled;
        case newui::vkUpArrow: model_.moveSelection(-1); return newui::SyncReturn::Handled;
        case newui::vkDownArrow: model_.moveSelection(1); return newui::SyncReturn::Handled;
        case newui::vkPgUp: model_.moveSelection(-page); return newui::SyncReturn::Handled;
        case newui::vkPgDown: model_.moveSelection(page); return newui::SyncReturn::Handled;
        default: break;
        }
        (void)keyMask;
        return newui::SyncReturn::Ignored;
    }

    void QuickPickView::refresh()
    {
        list_->refresh();
        note_->setText(model_.footer());
        redraw();
    }
}
