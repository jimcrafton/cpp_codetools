#include "HistoryView.h"

#include <Settings.h>

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/segmentedcontrol.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <stdexcept>

namespace codetools
{
    using Role = newui::UIColorRole;

    namespace
    {
        constexpr float kFadedAlpha = 0.3f;

        BLRgba32 laneColor(std::size_t color)
        {
            // The main branch has the first to itself.
            const std::size_t at = color == 0 ? 0 : 1 + (color - 1) % (HistoryListItem::kColors - 1);
            return newui::UIColorManager::colorFor(static_cast<Role>(static_cast<std::size_t>(Role::SeriesColor1) + at)).toBLRgba32();
        }

        void fillItems(newui::StringListModel& model, std::vector<std::string> items)
        {
            model.items() = std::move(items);
            model.onChanged(model);
        }
    }

    float HistoryListItem::graphWidth(const HistoryModel& model, float rowWidth)
    {
        const std::size_t lanes = model.layout().lanes;
        const float wanted = kEdge * 2.0f + kLane * static_cast<float>(lanes > 0 ? lanes - 1 : 0);
        return wanted < rowWidth * kMostGraph ? wanted : rowWidth * kMostGraph;
    }

    std::vector<std::pair<float, float>> HistoryListItem::labelSpans(const HistoryModel& model, std::size_t row, float rowWidth)
    {
        std::vector<std::pair<float, float>> spans;
        const git::GraphRow& shown = model.layout().rows[row];
        if (shown.folded())
        {
            return spans;
        }
        const newui::Font font = newui::FontManager::uiFont();
        float left = graphWidth(model, rowWidth) + kGap;
        for (const HistoryModel::Label& label : model.labelsOf(shown.commits.front()))
        {
            const float wanted = static_cast<float>(font.measureText(label.name).width) + kLabelPad * 2.0f;
            const float width = wanted < kMostLabel ? wanted : kMostLabel;
            spans.push_back({ left, width });
            left += width + kGap;
        }
        return spans;
    }

    void HistoryListItem::paintGraph(BLContext& ctx, const newui::Rect& bounds, const HistoryModel& model, std::size_t row)
    {
        const git::GraphRow& shown = model.layout().rows[row];
        const double top = bounds.top();
        const double height = bounds.size().height;
        const double middle = top + height * 0.5;
        const auto at = [&bounds](std::size_t lane) { return bounds.left() + kEdge + static_cast<double>(lane) * kLane; };
        ctx.save();
        ctx.clip_to_rect(BLRect(bounds.left(), top, graphWidth(model, bounds.size().width), height));
        ctx.set_stroke_width(2.0);
        const auto draw = [&](const std::vector<git::GraphLine>& lines, double y0, double y1) {
            for (const git::GraphLine& line : lines)
            {
                BLPath path;
                path.move_to(at(line.from), y0);
                if (line.from == line.to)
                {
                    path.line_to(at(line.to), y1);
                }
                else
                {
                    const double half = (y0 + y1) * 0.5;
                    path.cubic_to(at(line.from), half, at(line.to), half, at(line.to), y1);
                }
                ctx.set_stroke_style(laneColor(line.color));
                ctx.stroke_path(path);
            }
        };
        draw(shown.above, top, middle);
        draw(shown.below, middle, top + height);
        const BLRgba32 color = laneColor(shown.color);
        const BLRgba32 background = newui::UIColorManager::colorFor(Role::ControlBackground).toBLRgba32();
        const double x = at(shown.lane);
        ctx.set_stroke_style(color);
        if (shown.folded())
        {
            const BLRoundRect pill(x - 4.0, middle - 7.0, 8.0, 14.0, 3.0);
            ctx.set_fill_style(background);
            ctx.fill_round_rect(pill);
            ctx.stroke_round_rect(pill);
            ctx.set_fill_style(color);
            for (const double dot : { -3.0, 0.0, 3.0 })
            {
                ctx.fill_circle(BLCircle(x, middle + dot, 0.9));
            }
        }
        else
        {
            ctx.set_fill_style(shown.merge ? background : color);
            ctx.fill_circle(BLCircle(x, middle, 4.0));
            ctx.stroke_circle(BLCircle(x, middle, 4.0));
        }
        ctx.restore();
    }

    void HistoryListItem::paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller)
    {
        const auto* list = dynamic_cast<const HistoryListController*>(&controller);
        const HistoryModel* model = list != nullptr ? list->history() : nullptr;
        const newui::Font font = newui::FontManager::uiFont();
        const BLFont* face = font.blFont();
        if (model == nullptr || index >= model->size() || face == nullptr || !face->is_valid())
        {
            return;
        }
        newui::Item::paint(ctx, rect);
        if (isSelected())   // the lines go on through it, in their own colours
        {
            ctx.set_fill_style(newui::UIColorManager::colorFor(Role::ControlBackground).toBLRgba32());
            ctx.fill_rect(BLRect(rect.left(), rect.top(), graphWidth(*model, rect.size().width) + kGap - kSelectedLeft, rect.size().height));
        }
        const bool lit = isSelected();
        const auto color = [lit](Role role) { return newui::UIColorManager::colorFor(lit ? Role::HighlightText : role).toBLRgba32(); };
        const git::GraphRow& row = model->layout().rows[index];
        const BLFontMetrics& metrics = face->metrics();
        const double y = rect.top() + (rect.size().height - metrics.ascent - metrics.descent) * 0.5 + metrics.ascent;
        ctx.save();
        ctx.clip_to_rect(BLRect(rect.left(), rect.top(), rect.size().width, rect.size().height));
        ctx.set_global_alpha(model->isFaded(index) && !lit ? kFadedAlpha : 1.0f);
        paintGraph(ctx, rect, *model, index);

        double left = rect.left() + graphWidth(*model, rect.size().width) + kGap;
        const std::vector<std::pair<float, float>> spans = labelSpans(*model, index, rect.size().width);
        for (std::size_t i = 0; i < spans.size(); ++i)
        {
            const HistoryModel::Label& label = model->labelsOf(row.commits.front())[i];
            const BLRgba32 mark = lit ? color(Role::HighlightText) : label.tag ? color(Role::MutedText) : laneColor(row.color);
            const double height = rect.size().height - 7.0;
            const BLRoundRect box(rect.left() + spans[i].first + 0.5, rect.top() + 3.5, spans[i].second - 1.0, height, label.tag ? 2.0 : height * 0.5);
            ctx.save();
            if (label.current)
            {
                ctx.set_fill_style(mark);
                ctx.fill_round_rect(box);
            }
            ctx.set_stroke_style(mark);
            ctx.set_stroke_width(1.0);
            ctx.stroke_round_rect(box);
            ctx.clip_to_rect(BLRect(box.x, box.y, box.w - kLabelPad * 0.5, box.h));
            ctx.set_fill_style(label.current ? newui::UIColorManager::colorFor(lit ? Role::HighlightBackground : Role::ControlBackground).toBLRgba32() : mark);
            newui::fillText(ctx, newui::pixelSnappedText(ctx, BLPoint(rect.left() + spans[i].first + kLabelPad, y)), *face, label.name);
            ctx.restore();
            left = rect.left() + spans[i].first + spans[i].second + kGap;
        }

        const std::string date = model->dateOf(index);
        const double dateLeft = rect.left() + rect.size().width - kEdge - font.measureText(date).width;
        ctx.set_fill_style(color(Role::MutedText));
        newui::fillText(ctx, newui::pixelSnappedText(ctx, BLPoint(dateLeft, y)), *face, date);
        if (dateLeft - kEdge > left)
        {
            ctx.clip_to_rect(BLRect(left, rect.top(), dateLeft - kEdge - left, rect.size().height));
            ctx.set_fill_style(color(row.folded() || row.merge ? Role::MutedText : Role::ControlText));
            newui::fillText(ctx, newui::pixelSnappedText(ctx, BLPoint(left, y)), *face, model->textOf(index));
        }
        ctx.restore();
    }

    newui::ListItem* HistoryListController::createItem(std::size_t)
    {
        if (pool_.empty())
        {
            return new HistoryListItem();
        }
        newui::ListItem* item = pool_.back().release();
        pool_.pop_back();
        return item;
    }

    void HistoryListController::releaseItem(newui::Item* item)
    {
        if (auto* row = dynamic_cast<HistoryListItem*>(item))
        {
            pool_.emplace_back(row);
            return;
        }
        newui::ListController::releaseItem(item);
    }

    template <typename T>
    T* HistoryView::need(const char* name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("HistoryView: githistory.newui has no view named \"") + name + "\"");
        }
        return view;
    }

    HistoryView::HistoryView()
    {
        setName("gitHistoryView");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("githistory"));
        if (content == nullptr)
        {
            throw std::runtime_error("HistoryView: githistory.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        folds_ = need<newui::SegmentedControl>("historyFolds");
        branches_ = need<newui::DropDownList>("historyBranch");
        find_ = need<newui::TextField>("historyFind");
        about_ = need<newui::Label>("historyAbout");
        list_ = need<newui::ListView>("historyList");
        subject_ = need<newui::Label>("historySubject");
        facts_ = need<newui::Label>("historyFacts");
        author_ = need<newui::Label>("historyAuthor");
        where_ = need<newui::Label>("historyWhere");
        for (const char* name : { "historyParent", "historyParent2" })
        {
            parents_.push_back(need<newui::Label>(name));
            parents_.back()->setHotLink(true);
        }
        fileCount_ = need<newui::Label>("historyFileCount");
        files_ = need<newui::ListView>("historyFiles");
        branches_->setModel(new newui::StringListModel());   // adopted, as the next
        files_->setModel(new newui::StringListModel());
    }

    void HistoryView::bind(HistoryModel& model)
    {
        model_ = &model;
        rows_ = new HistoryListController(model);
        list_->setController(rows_);   // adopted, as its model
        rowCount_ = new newui::StringListModel();
        list_->setModel(rowCount_);
        folds_->setSelectedIndex(model.folded() ? 0 : 1);

        connect(model.onChanged, [this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(model.onSelected, [this](HistoryModel&) {
            refreshDetails();
            return newui::SyncReturn::Ignored;
        });
        connect(model.onFilesChanged, [this](HistoryModel&) {
            refreshFiles();
            return newui::SyncReturn::Ignored;
        });
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            rows_->forget();
            return newui::SyncReturn::Ignored;
        });
        connect(folds_->onSelectionChanged, [this](newui::SegmentedControl&) {
            if (model_ != nullptr && !filling_)
            {
                const bool folded = folds_->selectedIndex() == 0;
                model_->setFolded(folded);
                onFoldChosen(*this, folded);
            }
            return newui::SyncReturn::Handled;
        });
        connect(branches_->onSelectionChanged, [this](newui::DropDownList&) {
            const std::size_t at = branches_->selectedIndex().value_or(0);
            if (!filling_ && at <= branchNames_.size())
            {
                pickBranch(at == 0 ? std::string() : branchNames_[at - 1]);
            }
            return newui::SyncReturn::Handled;
        });
        connect(find_->model().onChanged, [this](newui::Model&) {
            if (model_ == nullptr)
            {
                return newui::SyncReturn::Ignored;
            }
            model_->setFind(newui::utf16ToUtf8(find_->text()));
            const std::optional<std::size_t> row = model_->selectedRow();
            if (row && model_->isFaded(*row))
            {
                const std::size_t next = model_->nextLit(*row, 1);
                if (next != *row)
                {
                    model_->selectRow(next);
                }
            }
            return newui::SyncReturn::Ignored;
        });
        connect(find_->onKeyPreview, [this](newui::TextField&, std::uint32_t mask, int, int, std::uint32_t key) {
            const std::optional<std::size_t> row = model_ != nullptr ? model_->selectedRow() : std::nullopt;
            if (key == newui::vkReturn && row)
            {
                const std::size_t next = model_->nextLit(*row, (mask & newui::kmShift) != 0 ? -1 : 1);
                if (next != *row)
                {
                    model_->selectRow(next);
                }
                return newui::SyncReturn::Handled;
            }
            if (key == newui::vkEscape && !find_->text().empty())
            {
                find_->setText(u"");
                return newui::SyncReturn::Handled;
            }
            return newui::SyncReturn::Ignored;
        });
        connect(list_->onSelectionChanged, [this](newui::ListView&) {
            const std::optional<std::size_t> row = list_->selectedIndex();
            if (!filling_ && model_ != nullptr && row && *row < model_->size() && !model_->layout().rows[*row].folded())
            {
                model_->selectRow(*row);
            }
            return newui::SyncReturn::Handled;
        });
        connect(list_->onMouseUp, [this](newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t) {
            const std::optional<std::size_t> row = rowAt(at.y);
            if (model_ == nullptr || !row)
            {
                return newui::SyncReturn::Ignored;
            }
            if (model_->layout().rows[*row].folded())
            {
                if ((buttons & newui::mbmLeftButton) != 0)
                {
                    // Posted: the list is still in its own event.
                    newui::RunLoop::current().post(this, [this, commit = model_->layout().rows[*row].commits.front()]() {
                        if (model_ != nullptr && commit < model_->graph().size())
                        {
                            model_->select(commit);
                        }
                    });
                }
                return newui::SyncReturn::Ignored;
            }
            if ((buttons & newui::mbmRightButton) != 0)
            {
                ask(Action::Menu, list_->localToScreen(at));
                return newui::SyncReturn::Ignored;
            }
            const std::vector<std::pair<float, float>> spans = HistoryListItem::labelSpans(*model_, *row, list_->bounds().size().width);
            const std::vector<HistoryModel::Label>& labels = model_->labelsOf(model_->layout().rows[*row].commits.front());
            for (std::size_t i = 0; i < spans.size(); ++i)
            {
                if (!labels[i].tag && at.x >= spans[i].first && at.x < spans[i].first + spans[i].second)
                {
                    pickBranch(labels[i].name == model_->branch() ? std::string() : labels[i].name);
                    break;
                }
            }
            return newui::SyncReturn::Ignored;
        });
        connect(list_->onKeyDown, [this](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            const std::optional<std::size_t> row = list_->selectedIndex();
            if (key != newui::vkReturn || model_ == nullptr || !row || *row >= model_->size())
            {
                return newui::SyncReturn::Ignored;
            }
            if (model_->layout().rows[*row].folded())
            {
                model_->selectRow(*row);
            }
            else
            {
                ask(Action::ShowChanges);
            }
            return newui::SyncReturn::Handled;
        });
        connect(files_->onMouseDblClick, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            ask(Action::ShowChanges);
            return newui::SyncReturn::Ignored;
        });
        connect(files_->onKeyDown, [this](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            if (key != newui::vkReturn)
            {
                return newui::SyncReturn::Ignored;
            }
            ask(Action::ShowChanges);
            return newui::SyncReturn::Handled;
        });
        connect(files_->onMouseUp, [this](newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t) {
            if ((buttons & newui::mbmRightButton) != 0 && files_->selectedIndex())
            {
                ask(Action::FileMenu, files_->localToScreen(at));
            }
            return newui::SyncReturn::Ignored;
        });
        connect(list_->onMouseDblClick, [this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const std::optional<std::size_t> row = rowAt(at.y);
            if (row && !model_->layout().rows[*row].folded())
            {
                ask(Action::ShowChanges);
            }
            return newui::SyncReturn::Ignored;
        });
        if (model.isOfFile())
        {
            folds_->setVisible(false);
            branches_->setVisible(false);
            need<newui::Button>("historyCompare")->setText("Compare");
            need<newui::Button>("historyBranchFrom")->setText("In Graph");
        }
        for (const auto& [name, action] : { std::pair<const char*, Action>{ "historyShowChanges", Action::ShowChanges }, { "historyCompare", Action::Compare },
                                            { "historyBranchFrom", model.isOfFile() ? Action::Graph : Action::Branch } })
        {
            buttons_.push_back(need<newui::Button>(name));
            connect(buttons_.back()->onClick, [this, action = action](newui::Control&) {
                ask(action);
                return newui::SyncReturn::Handled;
            });
        }
        for (std::size_t i = 0; i < parents_.size(); ++i)
        {
            connect(parents_[i]->onClick, [this, i](newui::Control&) {
                newui::RunLoop::current().post(this, [this, i]() {   // the link's text changes with it
                    if (model_ == nullptr || !model_->selected())
                    {
                        return;
                    }
                    const std::vector<std::string> ids = model_->beforeIt(*model_->selected());
                    const std::size_t parent = i < ids.size() ? model_->graph().indexOf(ids[i]) : git::CommitGraph::kNone;
                    if (parent != git::CommitGraph::kNone)   // else older than what was read
                    {
                        model_->select(parent);
                    }
                });
                return newui::SyncReturn::Handled;
            });
        }
        refresh();
        refreshDetails();
    }

    void HistoryView::beforeDestruction()
    {
        newui::RunLoop::current().cancelPosts(this);
        newui::SubView::beforeDestruction();
    }

    void HistoryView::ask(Action action, const newui::Point& at)
    {
        newui::RunLoop::current().post(this, [this, action, at]() {
            if (model_ != nullptr && model_->selected())
            {
                onAction(*this, action, at);
            }
        });
    }

    void HistoryView::pickBranch(const std::string& name)
    {
        if (model_ == nullptr)
        {
            return;
        }
        model_->setBranch(name);
        const git::Ref* ref = name.empty() ? nullptr : model_->history().refNamed(name);
        const std::size_t tip = ref != nullptr ? model_->graph().indexOf(ref->commit) : git::CommitGraph::kNone;
        if (tip != git::CommitGraph::kNone)
        {
            model_->select(tip);
        }
    }

    std::optional<std::size_t> HistoryView::rowAt(float y) const
    {
        const float height = rows_->resolvedItemHeight();
        const std::size_t row = y < 0.0f || height <= 0.0f ? git::CommitGraph::kNone : static_cast<std::size_t>(y / height);
        return model_ != nullptr && row < model_->size() ? std::optional<std::size_t>(row) : std::nullopt;
    }

    std::size_t HistoryView::selectedFile() const
    {
        return files_->selectedIndex().value_or(0);
    }

    void HistoryView::refresh()
    {
        if (model_ == nullptr)
        {
            return;
        }
        filling_ = true;
        // The height as it is now, as a number: the list adds up all its rows' at every paint.
        rows_->setDefaultItemHeight(0.0f);
        rows_->setDefaultItemHeight(rows_->resolvedItemHeight());
        about_->setText(model_->about());
        folds_->setSelectedIndex(model_->folded() ? 0 : 1);
        const std::vector<std::string> names = model_->branchNames();
        auto* choices = static_cast<newui::StringListModel*>(branches_->model());
        if (names != branchNames_ || choices->empty())
        {
            branchNames_ = names;
            std::vector<std::string> items = { "All branches" };
            items.insert(items.end(), names.begin(), names.end());
            fillItems(*choices, std::move(items));
        }
        std::size_t chosen = 0;
        for (std::size_t i = 0; i < branchNames_.size(); ++i)
        {
            chosen = branchNames_[i] == model_->branch() ? i + 1 : chosen;
        }
        branches_->setSelectedIndex(chosen);
        if (rowCount_->size() != model_->size())
        {
            list_->clearSelection();
            fillItems(*rowCount_, std::vector<std::string>(model_->size()));   // the items ask the model for the text
        }
        list_->setSelectedIndex(model_->selectedRow());
        list_->style().markDirty();
        filling_ = false;
    }

    void HistoryView::refreshDetails()
    {
        const std::optional<std::size_t> at = model_ != nullptr ? model_->selected() : std::nullopt;
        for (newui::Button* button : buttons_)
        {
            button->setEnabled(at.has_value());
        }
        std::string facts;
        std::string author;
        std::string where;
        std::vector<std::string> parents;
        if (at)
        {
            const git::Commit& commit = model_->history().commits[*at];
            const std::string& main = model_->history().main;
            facts = commit.id.substr(0, HistoryModel::kShortId) + ", " + HistoryModel::timeOf(commit.time);
            author = "By " + model_->authorOf(*at);
            where = commit.parents.empty() ? "The first commit" : main.empty() ? "" : (model_->inMain(*at) ? "In " : "Not in ") + main;
            if (const git::ComparedFile* change = model_->change())
            {
                where = change->state == git::FileState::Added     ? "Added the file"
                        : change->state == git::FileState::Deleted ? "Deleted the file"
                        : !change->oldPath.empty()                 ? "Renamed it from " + change->oldPath
                                                                   : "";
            }
            for (const std::string& id : model_->beforeIt(*at))
            {
                const std::size_t parent = model_->graph().indexOf(id);
                parents.push_back((parents.empty() ? "After " : "Merges ") + id.substr(0, HistoryModel::kShortId) +
                                  (parent != git::CommitGraph::kNone ? " " + model_->history().commits[parent].subject : ""));
            }
        }
        subject_->setText(at ? model_->history().commits[*at].subject : "");
        facts_->setText(facts);
        author_->setText(author);
        where_->setText(where);
        where_->setVisible(!where.empty());
        for (std::size_t i = 0; i < parents_.size(); ++i)
        {
            parents_[i]->setText(i < parents.size() ? parents[i] : "");
            parents_[i]->setVisible(i < parents.size());
        }
        if (newui::View* details = subject_->parent())
        {
            details->updateLayout();
        }
        refreshFiles();
    }

    void HistoryView::refreshFiles()
    {
        std::vector<std::string> names;
        std::string count;
        if (model_ != nullptr && model_->selected())
        {
            for (const git::ComparedFile& file : model_->files())
            {
                names.push_back(std::string(git::stateLetter(file.state)) + "  " + file.path);
            }
            const bool merge = model_->graph().parents(*model_->selected()).size() > 1;
            count = !model_->filesRead() ? "Reading..." : std::to_string(names.size()) + (names.size() == 1 ? " file" : " files") + (merge ? " the merge brought in" : "");
        }
        fileCount_->setText(count);
        files_->clearSelection();
        std::optional<std::size_t> shown;   // a file's history: that file
        if (const git::ComparedFile* change = model_ != nullptr ? model_->change() : nullptr)
        {
            for (std::size_t i = 0; i < names.size(); ++i)
            {
                shown = model_->files()[i].path == change->path ? std::optional<std::size_t>(i) : shown;
            }
        }
        fillItems(*static_cast<newui::StringListModel*>(files_->model()), std::move(names));
        if (shown)
        {
            files_->setSelectedIndex(shown);
        }
    }

    void HistoryView::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        if (model_ == nullptr)
        {
            return;
        }
        const newui::Point origin = rootToLocal(list_->localToRoot(newui::Point(0.0f, 0.0f)));
        const float height = rows_->resolvedItemHeight();
        const float width = list_->bounds().size().width;
        for (std::size_t i = 0; i < model_->size(); ++i)
        {
            const git::GraphRow& row = model_->layout().rows[i];
            newui::AutomationItem item;
            item.kind = row.folded() ? "fold" : row.merge ? "merge" : "commit";
            item.text = model_->textOf(i);
            for (const HistoryModel::Label& label : row.folded() ? std::vector<HistoryModel::Label>() : model_->labelsOf(row.commits.front()))
            {
                item.detail += (item.detail.empty() ? "" : ", ") + label.name;
            }
            item.detail += model_->isFaded(i) ? " faded" : "";
            item.parent = std::to_string(row.lane);
            item.selected = model_->selectedRow() == i;
            item.bounds = newui::Rect(origin.x, origin.y + height * static_cast<float>(i), width, height);
            out.push_back(std::move(item));
        }
    }

    HistoryEditor::HistoryEditor(HWND parent)
    {
        constexpr float kInitialSize = 100.0f;
        auto root = std::make_unique<newui::RootView>(parent, CodeToolsVsix::NativeEditManager::moduleHandle(),
                                                      newui::Rect(0.0f, 0.0f, kInitialSize, kInitialSize), "gitHistoryRoot");
        root->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* view = new HistoryView();
        view->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        root->addChild(view);
        if (!root->initialize())
        {
            return;   // no RootView: windowHandle() reports the failure
        }
        setRootView(std::move(root));
    }

    HistoryView* HistoryEditor::view() const
    {
        newui::RootView* root = getRootView();
        return root != nullptr ? dynamic_cast<HistoryView*>(root->findView("gitHistoryView")) : nullptr;
    }

    bool HistoryEditor::load(const wchar_t*, std::size_t)
    {
        return false;
    }

    bool HistoryEditor::save(const wchar_t*, std::size_t)
    {
        return false;
    }

    bool HistoryEditor::execCommand(EditorCommand, std::uint32_t, const EditorCommandArgs*)
    {
        return false;   // no text to edit
    }
}
