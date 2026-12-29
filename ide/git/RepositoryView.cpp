#include "RepositoryView.h"

#include "GitModel.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/mouse_constants.h>
#include <newui/runloop.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <stdexcept>

namespace codetools
{
    void RepositoryListItem::paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller)
    {
        const auto* list = dynamic_cast<const RepositoryListController*>(&controller);
        const newui::Font font = newui::FontManager::uiFont();
        const BLFont* face = font.blFont();
        if (list == nullptr || index >= list->rows().size() || face == nullptr || !face->is_valid())
        {
            return;
        }
        using Role = newui::UIColorRole;
        const RepositoryRow& row = list->rows()[index];
        if (!row.heading)
        {
            newui::Item::paint(ctx, rect);
        }
        const bool lit = isSelected() && !row.heading;
        const auto color = [lit](Role role) { return newui::UIColorManager::colorFor(lit ? Role::HighlightText : role).toBLRgba32(); };
        const newui::Rect bounds = row.heading ? rect : clientBounds();
        const BLFontMetrics& metrics = face->metrics();
        const double y = bounds.top() + (bounds.size().height - metrics.ascent - metrics.descent) * 0.5 + metrics.ascent;
        const double right = bounds.left() + bounds.size().width - kEdge;
        const double left = bounds.left() + (row.group ? kGroupIndent : row.heading ? kEdge : kIndent);
        ctx.save();
        ctx.clip_to_rect(BLRect(bounds.left(), bounds.top(), bounds.size().width, bounds.size().height));
        if (row.heading && !row.group && index > 0)
        {
            ctx.set_fill_style(color(Role::ControlBorder));
            ctx.fill_rect(BLRect(bounds.left(), bounds.top(), bounds.size().width, 1.0));
        }
        if (!row.heading && row.kind == RepositoryRow::Kind::Branch)
        {
            const BLCircle dot(bounds.left() + kIndent * 0.5 + 1.0, bounds.top() + bounds.size().height * 0.5, 4.0);
            if (row.current)
            {
                ctx.set_fill_style(color(Role::LinkText));
                ctx.fill_circle(dot);
            }
            else
            {
                ctx.set_stroke_style(color(Role::MutedText));
                ctx.set_stroke_width(1.25);
                ctx.stroke_circle(dot);
            }
        }
        // The detail keeps its place; a long name is cut before it, but not to less than half the row.
        const double wanted = font.measureText(row.detail).width;
        const double half = (right - left) * 0.5;
        const double detailLeft = wanted > half ? right - half : right - wanted;
        ctx.set_fill_style(color(row.heading ? Role::LinkText : row.merged ? Role::DiffAddedMark : Role::MutedText));
        if (!row.detail.empty())
        {
            newui::fillText(ctx, newui::pixelSnappedText(ctx, BLPoint(detailLeft, y)), *face, row.detail);
        }
        ctx.clip_to_rect(BLRect(bounds.left(), bounds.top(), detailLeft - kEdge - bounds.left(), bounds.size().height));
        ctx.set_fill_style(color(row.group ? Role::MutedText : row.kind == RepositoryRow::Kind::Command ? Role::LinkText : Role::ControlText));
        newui::fillText(ctx, newui::pixelSnappedText(ctx, BLPoint(left, y)), *face, row.text);
        ctx.restore();
    }

    void RepositoryListController::setRows(std::vector<RepositoryRow> rows)
    {
        rows_ = std::move(rows);
        std::vector<bool> headings;
        for (const RepositoryRow& row : rows_)
        {
            headings.push_back(row.heading);
        }
        setHeadings(std::move(headings));
    }

    newui::ListItem* RepositoryListController::createItem(std::size_t)
    {
        if (pool_.empty())
        {
            return new RepositoryListItem();
        }
        newui::ListItem* item = pool_.back().release();
        pool_.pop_back();
        return item;
    }

    void RepositoryListController::releaseItem(newui::Item* item)
    {
        if (auto* row = dynamic_cast<RepositoryListItem*>(item))
        {
            pool_.emplace_back(row);
            return;
        }
        newui::GroupedListController::releaseItem(item);
    }

    template <typename T>
    T* RepositoryView::need(const char* name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("RepositoryView: repositorypanel.newui has no view named \"") + name + "\"");
        }
        return view;
    }

    RepositoryView::RepositoryView(GitModel& git, RepositoryModel& model) : git_(&git), model_(&model)
    {
        setName("repositoryView");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("repositorypanel"));
        if (content == nullptr)
        {
            throw std::runtime_error("RepositoryView: repositorypanel.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        title_ = need<newui::Label>("repositoryBranch");
        about_ = need<newui::Label>("repositoryAbout");
        list_ = need<newui::ListView>("repositoryList");
        rows_ = new RepositoryListController();
        list_->setController(rows_);                    // adopted, as the model
        list_->setModel(new newui::StringListModel());

        connect(git.onChanged, [this](newui::Model&) {
            refreshHeader();
            return newui::SyncReturn::Ignored;
        });
        connect(git.onFreeing(), [this](newui::Component&) {
            git_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(model.onChanged, [this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        for (const auto& [name, command] : { std::pair<const char*, const char*>{ "repositoryFetch", "git.fetch" }, { "repositoryPull", "git.pull" },
                                             { "repositoryPush", "git.push" }, { "repositoryHistory", "git.history" } })
        {
            buttons_.push_back(need<newui::Button>(name));
            connect(buttons_.back()->onClick, [this, command = std::string(command)](newui::Control&) {
                newui::RunLoop::current().post(this, [this, command]() { onCommand(*this, command); });
                return newui::SyncReturn::Handled;
            });
        }
        connect(list_->onSelectionChanged, [this](newui::ListView&) {
            const std::optional<std::size_t> at = list_->selectedIndex();
            if (at && rows_->isHeading(*at))
            {
                const std::size_t next = rows_->nextSelectable(*at, selectedRow_);
                list_->setSelectedIndex(rows_->isHeading(next) ? std::nullopt : std::optional<std::size_t>(next));
            }
            else if (at)
            {
                selectedRow_ = *at;
            }
            return newui::SyncReturn::Handled;
        });
        connect(list_->onMouseUp, [this](newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t) {
            const std::optional<std::size_t> row = rowAt(at.y);
            if (!row)
            {
                return newui::SyncReturn::Ignored;
            }
            if (!rows_->isHeading(*row))
            {
                if ((buttons & newui::mbmRightButton) != 0)
                {
                    ask(Action::Menu, *row, at);
                }
                else if (rows_->rows()[*row].kind == RepositoryRow::Kind::Command)
                {
                    ask(Action::Open, *row, at);
                }
            }
            else if ((buttons & newui::mbmLeftButton) != 0 && at.x >= list_->bounds().size().width - RepositoryListItem::kButtonWidth &&
                     !rows_->rows()[*row].detail.empty())
            {
                ask(Action::Add, *row, at);
            }
            return newui::SyncReturn::Ignored;
        });
        connect(list_->onMouseDblClick, [this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const std::optional<std::size_t> row = rowAt(at.y);
            if (row && !rows_->isHeading(*row) && rows_->rows()[*row].kind != RepositoryRow::Kind::Command)   // that is one click
            {
                ask(Action::Open, *row, at);
            }
            return newui::SyncReturn::Ignored;
        });
        connect(list_->onKeyDown, [this](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            const std::optional<std::size_t> row = list_->selectedIndex();
            if (key != newui::vkReturn || !row || rows_->isHeading(*row))
            {
                return newui::SyncReturn::Ignored;
            }
            ask(Action::Menu, *row, newui::Point(RepositoryListItem::kIndent, topOf(*row) + rows_->itemHeight(*row)));
            return newui::SyncReturn::Handled;
        });
        refresh();
        refreshHeader();
    }

    void RepositoryView::beforeDestruction()
    {
        newui::RunLoop::current().cancelPosts(this);
        newui::SubView::beforeDestruction();
    }

    void RepositoryView::ask(Action action, std::size_t row, const newui::Point& at)
    {
        newui::RunLoop::current().post(this, [this, action, what = rows_->rows()[row], place = list_->localToScreen(at)]() { onAction(*this, action, what, place); });
    }

    float RepositoryView::topOf(std::size_t row) const
    {
        float top = 0.0f;
        for (std::size_t i = 0; i < row; ++i)
        {
            top += rows_->itemHeight(i);
        }
        return top;
    }

    std::optional<std::size_t> RepositoryView::rowAt(float y) const
    {
        float top = 0.0f;
        for (std::size_t i = 0; y >= 0.0f && i < rows_->rows().size(); ++i)
        {
            top += rows_->itemHeight(i);
            if (y < top)
            {
                return i;
            }
        }
        return std::nullopt;
    }

    void RepositoryView::refreshHeader()
    {
        const bool ready = git_ != nullptr && git_->ready();
        const bool merging = model_ != nullptr && model_->info().merging;
        title_->setText(ready ? git_->branchText() : "");
        about_->setText(git_ == nullptr                              ? ""
                        : git_->state() == GitModel::State::None    ? git_->note()
                        : !ready                                    ? "Reading..."
                        : merging                                   ? "A merge isn't finished: fix the conflicts, stage, commit"
                        : git_->status().commit.empty()             ? "No commit yet"
                        : git_->status().branch.empty()             ? "Not on a branch"
                        : git_->status().upstream.empty()           ? "Follows no remote branch"
                                                                    : "Follows " + git_->status().upstream);
        for (newui::Button* button : buttons_)
        {
            button->setEnabled(ready && git_->action().empty());
        }
    }

    void RepositoryView::refresh()
    {
        if (model_ == nullptr)
        {
            return;
        }
        refreshHeader();
        const std::vector<RepositoryRow>& rows = model_->rows();
        if (rows == rows_->rows())
        {
            return;
        }
        const std::optional<std::size_t> at = list_->selectedIndex();
        const std::optional<RepositoryRow> before = at && *at < rows_->rows().size() ? std::optional<RepositoryRow>(rows_->rows()[*at]) : std::nullopt;
        list_->clearSelection();
        auto* texts = static_cast<newui::StringListModel*>(list_->model());
        texts->items().clear();
        rows_->setRows(rows);
        for (const RepositoryRow& row : rows)
        {
            texts->items().push_back(row.text);
        }
        texts->onChanged(*texts);
        for (std::size_t i = 0; before && i < rows.size(); ++i)
        {
            if (!rows[i].heading && rows[i].kind == before->kind && rows[i].id == before->id && rows[i].remote == before->remote)
            {
                list_->setSelectedIndex(i);
                break;
            }
        }
    }

    void RepositoryView::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        static constexpr const char* kKinds[] = { "branch", "remote", "stash", "tag", "worktree", "setting", "command" };
        const newui::Point origin = rootToLocal(list_->localToRoot(newui::Point(0.0f, 0.0f)));
        const std::optional<std::size_t> selected = list_->selectedIndex();
        float top = origin.y;
        for (std::size_t i = 0; i < rows_->rows().size(); ++i)
        {
            const RepositoryRow& row = rows_->rows()[i];
            newui::AutomationItem item;
            item.kind = row.heading ? "heading" : kKinds[static_cast<std::size_t>(row.kind)];
            item.text = row.text;
            item.detail = row.detail + (row.current ? ", current" : "");
            item.selected = selected == i;
            const float height = rows_->itemHeight(i);
            const float width = list_->bounds().size().width;
            // A heading's middle is its button's.
            item.bounds = row.heading ? newui::Rect(origin.x + width - RepositoryListItem::kButtonWidth, top, RepositoryListItem::kButtonWidth, height)
                                      : newui::Rect(origin.x, top, width, height);
            top += height;
            out.push_back(std::move(item));
        }
    }
}
