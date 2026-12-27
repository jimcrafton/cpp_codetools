#include "ReferencesPanel.h"

#include "ReferencesModel.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/models.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/uicolormanager.h>

#include <filesystem>
#include <stdexcept>

namespace codetools
{
    using CodeToolsVsix::SymbolUsePlace;

    namespace
    {
        constexpr float kLineWidth = 52.0f;    // the line number's column
        constexpr float kKindWidth = 92.0f;    // the kind's
        constexpr float kFontSize = 12.0f;
        constexpr std::uint32_t kMarkAlpha = 90;

        double widthOf(const BLFont& font, const std::string& text)
        {
            BLGlyphBuffer glyphs;
            glyphs.set_utf8_text(text.data(), text.size());
            font.shape(glyphs);
            BLTextMetrics metrics;
            font.get_text_metrics(glyphs, metrics);
            return metrics.advance.x;
        }

        // Tabs as one space each, so the marks stay over the name.
        std::string shownText(const SymbolUsePlace& use)
        {
            std::string text = use.lineText;
            for (char& c : text)
            {
                c = c == '\t' ? ' ' : c;
            }
            return text;
        }

        std::string kindText(const SymbolUsePlace& use)
        {
            return use.note.rfind("becomes ", 0) == 0 ? use.note : CodeToolsVsix::useKindName(use.kind);
        }
    }

    std::string ReferenceRow::text() const
    {
        if (!heading.empty())
        {
            return heading;
        }
        return std::to_string(use.line) + ": " + use.lineText + " [" + kindText(use) + "]";
    }

    void ReferenceListItem::paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller)
    {
        newui::Item::paint(ctx, rect);
        const auto* list = dynamic_cast<const ReferencesListController*>(&controller);
        if (list == nullptr || index >= list->rows().size())
        {
            return;
        }
        const SymbolUsePlace& use = list->rows()[index].use;
        const newui::Font codeFont = newui::FontManager::monospaceFont(kFontSize);
        const BLFont* font = codeFont.blFont();
        if (font == nullptr || !font->is_valid())
        {
            return;
        }
        const newui::UIColorRole role = isSelected() ? newui::UIColorRole::HighlightText : newui::UIColorRole::ControlText;
        const BLRgba32 textColor = newui::UIColorManager::colorFor(role).toBLRgba32();
        const BLRgba32 muted = isSelected() ? textColor : newui::UIColorManager::colorFor(newui::UIColorRole::MutedText).toBLRgba32();
        const newui::Rect& bounds = clientBounds();
        const BLFontMetrics& metrics = font->metrics();
        const double y = bounds.top() + (bounds.size().height - metrics.ascent - metrics.descent) * 0.5 + metrics.ascent;
        const std::string number = std::to_string(use.line);
        const double left = bounds.left() + kLineWidth + kKindWidth;

        ctx.save();
        ctx.clip_to_rect(BLRect(bounds.left(), bounds.top(), bounds.size().width, bounds.size().height));
        ctx.set_fill_style(muted);
        newui::fillText(ctx, BLPoint(bounds.left() + kLineWidth - 10.0 - widthOf(*font, number), y), *font, number);
        newui::fillText(ctx, BLPoint(bounds.left() + kLineWidth, y), *font, kindText(use).substr(0, 12));
        const std::string text = shownText(use);
        BLRgba32 markColor = newui::UIColorManager::colorFor(newui::UIColorRole::HighlightBackground).toBLRgba32();
        markColor = BLRgba32(markColor.r(), markColor.g(), markColor.b(), kMarkAlpha);
        if (isSelected())
        {
            markColor = BLRgba32(textColor.r(), textColor.g(), textColor.b(), kMarkAlpha);
        }
        ctx.set_fill_style(markColor);
        for (const auto& mark : use.marks)
        {
            if (mark.first + mark.second <= text.size())
            {
                ctx.fill_rect(BLRect(left + widthOf(*font, text.substr(0, mark.first)), bounds.top() + 1.0,
                                     widthOf(*font, text.substr(mark.first, mark.second)), bounds.size().height - 2.0));
            }
        }
        ctx.set_fill_style(textColor);
        newui::fillText(ctx, BLPoint(left, y), *font, text);
        ctx.restore();
    }

    void ReferencesListController::setRows(std::vector<ReferenceRow> rows)
    {
        rows_ = std::move(rows);
        markHeadings();
    }

    void ReferencesListController::appendRows(std::vector<ReferenceRow> rows)
    {
        rows_.insert(rows_.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
        markHeadings();
    }

    void ReferencesListController::markHeadings()
    {
        std::vector<bool> headings;
        for (const ReferenceRow& row : rows_)
        {
            headings.push_back(!row.heading.empty());
        }
        setHeadings(std::move(headings));
    }

    newui::ListItem* ReferencesListController::createItem(std::size_t index)
    {
        if (isHeading(index))
        {
            return newui::GroupedListController::createItem(index);
        }
        if (pool_.empty())
        {
            return new ReferenceListItem();
        }
        newui::ListItem* item = pool_.back().release();
        pool_.pop_back();
        return item;
    }

    void ReferencesListController::releaseItem(newui::Item* item)
    {
        if (auto* row = dynamic_cast<ReferenceListItem*>(item))
        {
            pool_.emplace_back(row);   // the base's pool holds another class
            return;
        }
        newui::GroupedListController::releaseItem(item);
    }

    template <typename T>
    T* ReferencesPanel::need(const char* name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("ReferencesPanel: referencespanel.newui has no view named \"") + name + "\"");
        }
        return view;
    }

    ReferencesPanel::ReferencesPanel(ReferencesModel& model) : model_(&model)
    {
        setName("referencesPanelView");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("referencespanel"));
        if (content == nullptr)
        {
            throw std::runtime_error("ReferencesPanel: referencespanel.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        summary_ = need<newui::Label>("referencesSummary");
        searches_ = need<newui::DropDownList>("referencesSearches");
        kinds_ = need<newui::DropDownList>("referencesKinds");
        pin_ = need<newui::Button>("referencesPin");
        apply_ = need<newui::Button>("referencesApply");
        list_ = need<newui::ListView>("referencesList");
        searches_->setModel(new newui::StringListModel());   // adopted, as the ones below
        kinds_->setModel(new newui::StringListModel());
        rows_ = new ReferencesListController();
        list_->setController(rows_);
        list_->setModel(new newui::StringListModel());

        connect(model.onChanged, [this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(searches_->onSelectionChanged, [this](newui::DropDownList&) {
            const std::optional<std::size_t> at = searches_->selectedIndex();
            if (!filling_ && model_ != nullptr && at)
            {
                newui::RunLoop::current().post(this, [this, index = *at]() {   // its rows change: not inside its own event
                    if (model_ != nullptr && index < model_->searches().size())
                    {
                        model_->show(index);
                    }
                });
            }
            return newui::SyncReturn::Handled;
        });
        connect(kinds_->onSelectionChanged, [this](newui::DropDownList&) {
            const std::optional<std::size_t> at = kinds_->selectedIndex();
            if (!filling_ && model_ != nullptr && at)
            {
                newui::RunLoop::current().post(this, [this, index = *at]() {
                    if (model_ == nullptr)
                    {
                        return;
                    }
                    const auto kinds = model_->kinds();
                    model_->setFilter(index > 0 && index <= kinds.size() ? std::optional<CodeToolsVsix::UseKind>(kinds[index - 1].first)
                                                                         : std::nullopt);
                });
            }
            return newui::SyncReturn::Handled;
        });
        connect(pin_->onClick, [this](newui::Control&) {
            if (model_ != nullptr && model_->shown() != nullptr)
            {
                model_->setPinned(!model_->shown()->pinned);
            }
            return newui::SyncReturn::Handled;
        });
        connect(apply_->onClick, [this](newui::Control&) {
            newui::RunLoop::current().post(this, [this]() { onApply(*this); });
            return newui::SyncReturn::Handled;
        });
        connect(list_->onSelectionChanged, [this](newui::ListView&) {
            const std::optional<std::size_t> at = list_->selectedIndex();
            if (at && rows_->isHeading(*at))
            {
                list_->setSelectedIndex(rows_->nextSelectable(*at, selectedRow_));
            }
            else if (at)
            {
                selectedRow_ = *at;
            }
            return newui::SyncReturn::Handled;
        });
        connect(list_->onMouseUp, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            openSelected();   // the press selected the row
            return newui::SyncReturn::Ignored;
        });
        connect(list_->onKeyDown, [this](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            if (key == newui::vkEscape)
            {
                newui::RunLoop::current().post(this, [this]() { onEscape(*this); });
                return newui::SyncReturn::Handled;
            }
            if (key != newui::vkReturn)
            {
                return newui::SyncReturn::Ignored;
            }
            openSelected();
            return newui::SyncReturn::Handled;
        });
        refresh();
    }

    void ReferencesPanel::beforeDestruction()
    {
        newui::RunLoop::current().cancelPosts(this);
        newui::SubView::beforeDestruction();
    }

    void ReferencesPanel::takeFocus()
    {
        if (newui::RootView* root = rootView())
        {
            root->setFocusedSubView(list_);
        }
    }

    void ReferencesPanel::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        const std::optional<std::size_t> selected = list_->selectedIndex();
        const newui::Point origin = rootToLocal(list_->localToRoot(newui::Point(0.0f, 0.0f)));
        float top = origin.y;
        for (std::size_t i = 0; i < rows_->rows().size(); ++i)
        {
            const ReferenceRow& row = rows_->rows()[i];
            newui::AutomationItem item;
            item.kind = row.heading.empty() ? CodeToolsVsix::useKindName(row.use.kind) : "file";
            item.text = row.text();
            item.selected = selected == i;
            const float height = rows_->itemHeight(i);
            item.bounds = newui::Rect(origin.x, top, list_->bounds().size().width, height);
            top += height;
            out.push_back(std::move(item));
        }
    }

    std::optional<std::size_t> ReferencesPanel::selectedPosition() const
    {
        const std::optional<std::size_t> at = list_->selectedIndex();
        if (!at || *at >= rows_->rows().size() || rows_->isHeading(*at))
        {
            return std::nullopt;
        }
        return rows_->rows()[*at].position;
    }

    void ReferencesPanel::openSelected()
    {
        if (const std::optional<std::size_t> position = selectedPosition())
        {
            // Opening a tab moves the focus: not inside the list's event.
            newui::RunLoop::current().post(this, [this, at = *position]() { onOpen(*this, at); });
        }
    }

    std::vector<ReferenceRow> ReferencesPanel::rowsFrom(std::size_t from, std::string& file) const
    {
        std::vector<ReferenceRow> rows;
        for (std::size_t i = from; i < model_->visible().size(); ++i)
        {
            const SymbolUsePlace& use = *model_->use(i);
            if (use.file != file)
            {
                file = use.file;
                const std::filesystem::path path = std::filesystem::u8path(file).make_preferred();
                ReferenceRow heading;
                heading.heading = path.filename().u8string() + "   " + path.parent_path().u8string();
                rows.push_back(std::move(heading));
            }
            rows.push_back(ReferenceRow{ std::string(), use, i });
        }
        return rows;
    }

    void ReferencesPanel::refresh()
    {
        if (model_ == nullptr)
        {
            return;
        }
        filling_ = true;
        const ReferencesModel::Search* shown = model_->shown();
        summary_->setText(model_->summary());

        auto* names = static_cast<newui::StringListModel*>(searches_->model());
        names->clear();
        for (const ReferencesModel::Search& search : model_->searches())
        {
            names->addItem(search.found.name + (search.pinned ? " (pinned)" : ""));
        }
        searches_->setVisible(model_->searches().size() > 1);
        searches_->setSelectedIndex(shown != nullptr ? std::optional<std::size_t>(model_->shownIndex()) : std::nullopt);

        auto* kinds = static_cast<newui::StringListModel*>(kinds_->model());
        kinds->clear();
        kinds->addItem("All kinds");
        std::size_t filter = 0;
        const bool ofText = shown != nullptr && shown->ofText;
        for (const auto& kind : ofText ? std::vector<std::pair<CodeToolsVsix::UseKind, std::size_t>>() : model_->kinds())
        {
            kinds->addItem(std::string(CodeToolsVsix::useKindName(kind.first)) + " (" + std::to_string(kind.second) + ")");
            filter = model_->filter() == kind.first ? kinds->size() - 1 : filter;
        }
        kinds_->setSelectedIndex(filter);
        kinds_->setVisible(shown == nullptr || (!shown->rename && !ofText));
        pin_->setText(shown != nullptr && shown->pinned ? "Unpin" : "Pin");
        pin_->setEnabled(shown != nullptr);
        apply_->setVisible(shown != nullptr && shown->rename.has_value());
        apply_->setText(shown != nullptr && shown->rename && shown->rename->ofText ? "Replace all" : "Apply rename");

        // The rows, only when they changed: a step keeps the list where it is scrolled, and what a running search finds is
        // added below.
        const std::uint64_t id = shown != nullptr ? shown->id : 0;
        const std::size_t count = model_->visible().size();
        auto* texts = static_cast<newui::StringListModel*>(list_->model());
        const bool same = id == listedSearch_ && model_->filter() == listedFilter_ && count >= listed_;
        if (!same)
        {
            list_->clearSelection();
            selectedRow_ = 0;
            listedFile_.clear();
            listed_ = 0;
            rows_->setRows({});
            texts->items().clear();
        }
        if (!same || count > listed_)
        {
            std::vector<ReferenceRow> rows = rowsFrom(listed_, listedFile_);
            for (const ReferenceRow& row : rows)
            {
                texts->items().push_back(row.text());
            }
            rows_->appendRows(std::move(rows));
            texts->onChanged(*texts);
        }
        listedSearch_ = id;
        listedFilter_ = model_->filter();
        listed_ = count;
        std::optional<std::size_t> selected;
        for (std::size_t i = 0; model_->current() && i < rows_->rows().size(); ++i)
        {
            if (!rows_->isHeading(i) && rows_->rows()[i].position == *model_->current())
            {
                selected = i;
                break;
            }
        }
        if (selected && list_->selectedIndex() != selected)
        {
            list_->setSelectedIndex(selected);
        }
        filling_ = false;
        updateLayout();
        redraw();
    }
}
