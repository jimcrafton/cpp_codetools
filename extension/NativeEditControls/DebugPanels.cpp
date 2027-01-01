#include "DebugPanels.h"

#include "PaintUtils.h"

#include <newui/mouse_constants.h>
#include <newui/layout.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <memory>

namespace CodeToolsVsix
{
    namespace
    {
        std::string locationText(const dbg::SourceLocation& where)
        {
            if (where.line == 0)
            {
                return "no source";
            }
            return where.file.filename().string() + ":" + std::to_string(where.line);
        }

        bool rowKey(const std::any& key, std::size_t& row, std::size_t& column)
        {
            if (const auto* cell = std::any_cast<std::pair<std::size_t, std::size_t>>(&key))
            {
                row = cell->first;
                column = cell->second;
                return true;
            }
            return false;
        }

        // A vertical page: the given view (scrollable) fills it, under the header views.
        newui::SubView* makePage(const char* name, std::initializer_list<newui::SubView*> headers, newui::SubView* body)
        {
            auto* page = new newui::SubView();
            page->setName(name);
            page->setVisible(true);
            auto layout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
            layout->setSpacing(0.0f);
            layout->setPadding(0.0f);
            page->setLayout(std::move(layout));
            for (newui::SubView* header : headers)
            {
                header->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(0.0f));
                page->addChild(header);
            }
            auto* scroll = new newui::ScrollView();
            scroll->setName(std::string(name) + "Scroll");
            scroll->vBar()->useFluentStyle(true);
            scroll->hBar()->useFluentStyle(true);
            scroll->setVisible(true);
            scroll->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
            scroll->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBackground));
            scroll->addChild(body);
            page->addChild(scroll);
            return page;
        }
    }

    // ---- StackTableModel ----

    void StackTableModel::set(std::vector<dbg::StackFrame> frames, std::size_t selected, bool newStop)
    {
        frames_ = std::move(frames);
        selected_ = selected;
        if (newStop)
        {
            open_.clear();
        }
        rebuild();
        onChanged(*this);
    }

    void StackTableModel::setShowExternal(bool show)
    {
        if (show == showExternal_)
        {
            return;
        }
        showExternal_ = show;
        rebuild();
        onChanged(*this);
    }

    void StackTableModel::rebuild()
    {
        rows_.clear();
        for (std::size_t i = 0; i < frames_.size();)
        {
            std::size_t end = i;
            while (!showExternal_ && end < frames_.size() && frames_[end].external)
            {
                ++end;
            }
            if (end == i)
            {
                rows_.push_back({ i, 0 });
                ++i;
                continue;
            }
            for (std::size_t f = i; f < end; ++f)
            {
                if (frames_[f].index == selected_)
                {
                    open_.insert(i);
                }
            }
            rows_.push_back({ i, end - i });
            if (open_.count(i) != 0)
            {
                for (std::size_t f = i; f < end; ++f)
                {
                    rows_.push_back({ f, 0 });
                }
            }
            i = end;
        }
    }

    const dbg::StackFrame* StackTableModel::frameAt(std::size_t row) const
    {
        return row < rows_.size() && rows_[row].group == 0 ? &frames_[rows_[row].frame] : nullptr;
    }

    std::optional<std::size_t> StackTableModel::rowOf(std::size_t frameIndex) const
    {
        for (std::size_t row = 0; row < rows_.size(); ++row)
        {
            const dbg::StackFrame* frame = frameAt(row);
            if (frame != nullptr && frame->index == frameIndex)
            {
                return row;
            }
        }
        return std::nullopt;
    }

    std::size_t StackTableModel::groupSize(std::size_t row) const
    {
        return row < rows_.size() ? rows_[row].group : 0;
    }

    bool StackTableModel::groupOpen(std::size_t row) const
    {
        return groupSize(row) != 0 && open_.count(rows_[row].frame) != 0;
    }

    void StackTableModel::toggleGroup(std::size_t row)
    {
        if (groupSize(row) == 0)
        {
            return;
        }
        const std::size_t first = rows_[row].frame;
        if (open_.erase(first) == 0)
        {
            open_.insert(first);
        }
        rebuild();   // the selected frame's own stays open
        onChanged(*this);
    }

    std::string StackTableModel::columnTitle(std::size_t column) const
    {
        static const char* const titles[] = {"", "Function", "Location", "Module"};
        return column < 4 ? titles[column] : "";
    }

    std::any StackTableModel::value(const std::any& key)
    {
        std::size_t row = 0;
        std::size_t column = 0;
        if (!rowKey(key, row, column) || row >= rows_.size())
        {
            return std::any();
        }
        if (const std::size_t count = rows_[row].group; count != 0)
        {
            return column == 1 ? std::string("External code (") + std::to_string(count) + (count == 1 ? " frame)" : " frames)") : std::string();
        }
        const dbg::StackFrame& frame = frames_[rows_[row].frame];
        switch (column)
        {
        case 0: return std::string(frame.index == 0 ? "=>" : "");
        case 1: return frame.function;
        case 2: return locationText(frame.where);
        case 3: return frame.module;
        }
        return std::any();
    }

    // ---- BreakpointTableModel ----

    void BreakpointTableModel::set(std::vector<dbg::BreakpointInfo> breakpoints)
    {
        breakpoints_ = std::move(breakpoints);
        onChanged(*this);
    }

    std::string BreakpointTableModel::columnTitle(std::size_t column) const
    {
        static const char* const titles[] = {"Location", "Condition", "Bound to"};
        return column < 3 ? titles[column] : "";
    }

    std::any BreakpointTableModel::value(const std::any& key)
    {
        std::size_t row = 0;
        std::size_t column = 0;
        if (!rowKey(key, row, column) || row >= breakpoints_.size())
        {
            return std::any();
        }
        const dbg::BreakpointInfo& bp = breakpoints_[row];
        switch (column)
        {
        case 0:
            if (bp.kind == dbg::BreakpointKind::Data)
            {
                return (bp.enabled ? "" : "(off) ") + ("data, " + std::to_string(bp.size) + " bytes");
            }
            return (bp.enabled ? "" : "(off) ") + locationText(bp.requested);
        case 1:
            return bp.condition.empty() ? std::string("none") : bp.condition;
        case 2:
            if (bp.pending)
            {
                return std::string("pending");
            }
            if (bp.kind == dbg::BreakpointKind::Data)
            {
                return std::string("bound");
            }
            {
                std::string text = locationText(bp.bound);
                if (bp.addresses.size() > 1)
                {
                    text += ", " + std::to_string(bp.addresses.size()) + " addresses";
                }
                return bp.note.empty() ? text : text + " (" + bp.note + ")";
            }
        }
        return std::any();
    }

    // ---- VariableTreeModel ----

    std::string VariableTreeModel::rowText(const DebugController::VarNode& node)
    {
        std::string text = node.changed ? "* " : "";
        text += node.var.name;
        if (!node.error.empty())
        {
            return text + " = <" + node.error + ">";
        }
        if (!node.var.value.empty())
        {
            text += " = " + node.var.value;
        }
        if (!node.var.type.empty())
        {
            text += "   (" + node.var.type + ")";
        }
        return text;
    }

    bool VariableTreeModel::empty() const
    {
        return (watch_ ? debug_.watchNodes() : debug_.locals()).empty();
    }

    std::size_t VariableTreeModel::childCount(const std::vector<std::size_t>& path) const
    {
        if (path.empty())
        {
            return (watch_ ? debug_.watchNodes() : debug_.locals()).size();
        }
        const DebugController::VarNode* node = debug_.nodeAt(watch_, path);
        if (node == nullptr)
        {
            return 0;
        }
        if (node->loaded)
        {
            return node->children.size();
        }
        return node->var.hasChildren ? 1 : 0;   // the "..." placeholder
    }

    std::any VariableTreeModel::value(const std::any& key)
    {
        const auto* path = std::any_cast<std::vector<std::size_t>>(&key);
        if (path == nullptr || path->empty())
        {
            return std::any();
        }
        if (const DebugController::VarNode* node = debug_.nodeAt(watch_, *path))
        {
            return rowText(*node);
        }
        // Not a real node: the placeholder under an unloaded parent.
        std::vector<std::size_t> parent(path->begin(), path->end() - 1);
        if (!parent.empty())
        {
            const DebugController::VarNode* owner = debug_.nodeAt(watch_, parent);
            if (owner != nullptr && !owner->loaded && owner->var.hasChildren)
            {
                return std::string("...");
            }
        }
        return std::any();
    }

    // ---- VariableItem ----

    namespace
    {
        void paintTreeGlyph(BLContext& ctx, double cx, double cy, double size, bool expanded, const newui::Color& color)
        {
            const double half = size * 0.5;
            BLPath path;
            if (expanded)
            {
                path.move_to(cx - half, cy - half * 0.6);
                path.line_to(cx + half, cy - half * 0.6);
                path.line_to(cx, cy + half * 0.6);
            }
            else
            {
                path.move_to(cx - half * 0.6, cy - half);
                path.line_to(cx - half * 0.6, cy + half);
                path.line_to(cx + half * 0.6, cy);
            }
            path.close();
            ctx.save();
            ctx.set_fill_style(color.toBLRgba32());
            ctx.fill_path(path);
            ctx.restore();
        }

        // One cell of the call stack: a frame that is not the user's is dim, and so is the row that stands for several.
        class StackItem : public newui::TableItem
        {
        public:
            void paint(BLContext& ctx, const newui::Rect& rect, std::size_t row, std::size_t col, newui::TableController& controller) override
            {
                auto* model = dynamic_cast<StackTableModel*>(controller.model());
                const std::size_t group = model != nullptr ? model->groupSize(row) : 0;
                const dbg::StackFrame* frame = model != nullptr ? model->frameAt(row) : nullptr;
                if (isSelected() || (group == 0 && (frame == nullptr || !frame->external)))
                {
                    newui::TableItem::paint(ctx, rect, row, col, controller);
                    return;
                }
                Item::paint(ctx, rect);
                const newui::Rect cell = clientBounds();
                const newui::Color dim = newui::UIColorManager::colorFor(newui::UIColorRole::DisabledText);
                if (group != 0 && col == 0)
                {
                    paintTreeGlyph(ctx, cell.left() + newui::kTreeGlyphWidth * 0.5, cell.top() + cell.size().height * 0.5,
                        newui::kTreeGlyphWidth * 0.8, model->groupOpen(row), dim);
                    return;
                }
                paintText(ctx, cell, std::any_cast<std::string>(model->value(std::make_pair(row, col))), dim);
            }
        };

        // Paint-only row: expand glyph, then name | value | type as separate columns; a value that changed
        // since the last stop gets a tint behind it (the Designer grid's PropertyItem shape).
        class VariableItem : public newui::TreeItem
        {
        public:
            void paint(BLContext& ctx, const newui::Rect& rect, const std::vector<std::size_t>& path,
                newui::TreeController& controller) override
            {
                auto* model = dynamic_cast<VariableTreeModel*>(controller.model());
                if (model == nullptr)
                {
                    newui::TreeItem::paint(ctx, rect, path, controller);
                    return;
                }
                Item::paint(ctx, rect);   // selection/hover fill; also sets clientBounds()

                const newui::Rect row = clientBounds();
                const double indent = double(newui::treeDepthOf(path)) * newui::kTreeIndentWidth;
                const bool hasChildren = model->hasChildren(path);
                const newui::UIColorRole textRole = isSelected() ? newui::UIColorRole::HighlightText
                    : newui::UIColorRole::ControlText;
                const newui::Color text = newui::UIColorManager::colorFor(textRole);
                const newui::Color dim = newui::UIColorManager::colorFor(
                    isSelected() ? newui::UIColorRole::HighlightText : newui::UIColorRole::DisabledText);

                if (hasChildren)
                {
                    paintTreeGlyph(ctx, row.left() + indent + newui::kTreeGlyphWidth * 0.5,
                        row.top() + row.size().height * 0.5, newui::kTreeGlyphWidth * 0.8, controller.isExpanded(path), text);
                }

                const float nameLeft = float(row.left() + indent + newui::kTreeGlyphWidth);
                const float valueLeft = row.left() + row.size().width * VariableTreeController::kNameFraction;
                const float typeLeft = valueLeft + row.size().width * VariableTreeController::kValueFraction;
                const float top = row.top();
                const float height = row.size().height;
                const float pad = 6.0f;

                const DebugController::VarNode* node = model->nodeAt(path);
                if (node == nullptr)
                {
                    // The "..." placeholder under an unloaded parent.
                    paintText(ctx, newui::Rect(nameLeft, top, valueLeft - nameLeft, height), "...", dim);
                    return;
                }

                // Column dividers.
                ctx.save();
                ctx.set_stroke_style(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBorder).toBLRgba32());
                ctx.set_stroke_width(1.0);
                ctx.stroke_line(BLPoint(valueLeft, top), BLPoint(valueLeft, top + height));
                ctx.stroke_line(BLPoint(typeLeft, top), BLPoint(typeLeft, top + height));
                ctx.restore();

                paintText(ctx, newui::Rect(nameLeft, top, valueLeft - nameLeft - pad, height), node->var.name, text);

                const newui::Rect valueRect(valueLeft + pad, top, typeLeft - valueLeft - pad * 2.0f, height);
                if (node->changed && !isSelected())
                {
                    // No system "changed" color: a low-alpha HighlightBackground, the same trick as Item's hover fill.
                    ctx.save();
                    ctx.set_fill_style(newui::UIColorManager::colorFor(newui::UIColorRole::HighlightBackground).toBLRgba32());
                    ctx.set_fill_alpha(0.35);
                    ctx.fill_rect(BLRect(valueLeft + 1.0f, top, typeLeft - valueLeft - 1.0f, height));
                    ctx.restore();
                }
                if (!node->error.empty())
                {
                    paintText(ctx, valueRect, "<" + node->error + ">", dim);
                    return;
                }
                paintText(ctx, valueRect, node->var.value, text);
                paintText(ctx, newui::Rect(typeLeft + pad, top, row.right() - typeLeft - pad, height), node->var.type, dim);
            }

        };
    }

    newui::TableItem* StackTableController::createItem(std::size_t /*row*/, std::size_t /*col*/)
    {
        return new StackItem();
    }

    newui::TreeItem* VariableTreeController::createItem(const std::vector<std::size_t>& /*path*/)
    {
        return new VariableItem();
    }

    // ---- DebugPanels ----

    DebugPanels::DebugPanels(DebugController& debug) : debug_(debug)
    {
        tabs_ = new newui::TabControl();
        tabs_->setName("debugPanelsTabs");
        tabs_->setVisible(true);
        tabs_->useFluentStyle(true);

        auto makeTable = [](const char* name, std::unique_ptr<newui::TableModel> model, newui::TableController* controller = nullptr)
        {
            auto* table = new newui::TableView();
            if (controller != nullptr)
            {
                table->setController(controller);
            }
            table->setName(name);
            table->setVisible(true);
            table->controller().setRowHeaderWidth(0.0f);
            table->controller().setColumnWidth(0, 200.0f);
            table->setModel(model.release());
            return table;
        };

        // Call Stack
        {
            auto model = std::make_unique<StackTableModel>();
            stackModel_ = model.get();
            stackView_ = makeTable("debugStack", std::move(model), new StackTableController());
            stackView_->controller().setColumnWidth(0, 28.0f);
            stackView_->controller().setColumnWidth(1, 260.0f);
            stackView_->controller().setColumnWidth(2, 160.0f);
            stackView_->controller().setColumnWidth(3, 140.0f);
            stackView_->onSelectionChanged.add([this](newui::TableView& view)
            {
                if (updating_ || !view.hasActiveCell())
                {
                    return newui::SyncReturn::Ignored;
                }
                const std::size_t row = view.activeRow();
                const dbg::StackFrame* frame = stackModel_->frameAt(row);
                if (frame == nullptr || frame->index == debug_.selectedFrame())
                {
                    return newui::SyncReturn::Ignored;
                }
                debug_.selectFrame(frame->index);   // reports back through update()
                return newui::SyncReturn::Handled;
            });
            // An "External code" row opens on a click, Space or Enter, not when it is selected: the arrow keys pass it.
            const auto toggleGroup = [this](std::size_t row)
            {
                if (stackModel_->groupSize(row) == 0)
                {
                    return newui::SyncReturn::Ignored;
                }
                updating_ = true;
                stackModel_->toggleGroup(row);
                updating_ = false;
                return newui::SyncReturn::Handled;
            };
            stackView_->onMouseDown.add([this, toggleGroup](newui::View&, const newui::Point& pt, std::uint32_t buttons, std::uint32_t)
            {
                if ((buttons & newui::mbmLeftButton) == 0 || pt.y < stackView_->getClientBounds().top() + stackView_->controller().headerHeight())
                {
                    return newui::SyncReturn::Ignored;
                }
                // Anywhere across the row: its text is only in one column.
                for (std::size_t row = 0; row < stackModel_->rowCount(); ++row)
                {
                    const newui::Rect cell = stackView_->cellBounds(row, 0);
                    if (pt.y >= cell.top() && pt.y < cell.top() + cell.size().height)
                    {
                        return toggleGroup(row);
                    }
                }
                return newui::SyncReturn::Ignored;
            });
            stackView_->onKeyDown.add([this, toggleGroup](newui::View&, std::uint32_t, int, int, std::uint32_t vk)
            {
                const bool opens = vk == newui::vkSpaceBar || vk == newui::vkReturn;
                return opens && stackView_->hasActiveCell() ? toggleGroup(stackView_->activeRow()) : newui::SyncReturn::Ignored;
            });
            tabs_->addTab("Call Stack", makePage("debugStackPage", {}, stackView_));
        }

        auto makeTree = [this](const char* name, bool watch, VariableTreeModel*& modelOut)
        {
            auto* tree = new newui::TreeView();
            tree->setName(name);
            tree->setVisible(true);
            tree->setController(new VariableTreeController());
            auto model = std::make_unique<VariableTreeModel>(debug_, watch);
            modelOut = model.get();
            tree->setModel(model.release());
            tree->controller().onDataChanged.add([this, tree, watch, &modelOut](newui::TreeController&)
            {
                syncExpansion(*tree, watch, *modelOut);
                return newui::SyncReturn::Ignored;
            });
            return tree;
        };

        // Locals
        localsView_ = makeTree("debugLocals", false, localsModel_);
        tabs_->addTab("Locals", makePage("debugLocalsPage", {}, localsView_));

        // Watch: an input row above the tree; Delete removes the selected watch.
        {
            watchInput_ = new newui::TextField();
            watchInput_->setName("debugWatchInput");
            watchInput_->setVisible(true);
            watchInput_->setPlaceholder("Add watch expression, then Enter");
            watchInput_->onReturnPressed.add([this](newui::TextField&)
            {
                addWatchFromInput();
                return newui::SyncReturn::Handled;
            });
            watchView_ = makeTree("debugWatch", true, watchModel_);
            watchView_->onKeyDown.add([this](newui::View&, std::uint32_t, int, int, std::uint32_t vk)
            {
                if (vk != newui::vkDelete)
                {
                    return newui::SyncReturn::Ignored;
                }
                auto path = watchView_->selectedPath();
                if (path && path->size() == 1)
                {
                    debug_.removeWatch((*path)[0]);
                    return newui::SyncReturn::Handled;
                }
                return newui::SyncReturn::Ignored;
            });
            watchNote_ = new newui::Label();
            watchNote_->setName("debugWatchNote");
            watchNote_->setText("bob frame: watch takes C++ expressions, such as self->size.w (not self size w)");
            watchNote_->setTextAlignment(newui::TextAlignment::Left);
            watchNote_->setBounds(newui::Rect(0, 0, 100, kNoteHeight));
            watchNote_->setVisible(false);
            tabs_->addTab("Watch", makePage("debugWatchPage", { watchInput_, watchNote_ }, watchView_));
        }

        // Breakpoints
        {
            auto model = std::make_unique<BreakpointTableModel>();
            breakpointModel_ = model.get();
            breakpointsView_ = makeTable("debugBreakpoints", std::move(model));
            breakpointsView_->controller().setColumnWidth(0, 220.0f);
            breakpointsView_->controller().setColumnWidth(1, 200.0f);
            breakpointsView_->controller().setColumnWidth(2, 420.0f);
            breakpointsView_->onSelectionChanged.add([this](newui::TableView& view)
            {
                if (updating_ || !view.hasActiveCell() || !onShowSource)
                {
                    return newui::SyncReturn::Ignored;
                }
                const std::size_t row = view.activeRow();
                if (row < breakpointModel_->breakpoints().size())
                {
                    const dbg::BreakpointInfo& bp = breakpointModel_->breakpoints()[row];
                    onShowSource(bp.bound.line != 0 ? bp.bound : bp.requested);
                }
                return newui::SyncReturn::Handled;
            });
            breakpointsView_->onKeyDown.add([this](newui::View&, std::uint32_t, int, int, std::uint32_t vk)
            {
                if ((vk != newui::vkDelete && vk != newui::vkSpaceBar) || !breakpointsView_->hasActiveCell())
                {
                    return newui::SyncReturn::Ignored;
                }
                const std::size_t row = breakpointsView_->activeRow();
                if (row < breakpointModel_->breakpoints().size() && vk == newui::vkSpaceBar)
                {
                    const dbg::BreakpointInfo& bp = breakpointModel_->breakpoints()[row];
                    debug_.setBreakpointEnabled(bp.id, !bp.enabled);
                    return newui::SyncReturn::Handled;
                }
                if (row < breakpointModel_->breakpoints().size())
                {
                    debug_.removeBreakpoint(breakpointModel_->breakpoints()[row].id);
                    return newui::SyncReturn::Handled;
                }
                return newui::SyncReturn::Ignored;
            });
            tabs_->addTab("Breakpoints", makePage("debugBreakpointsPage", {}, breakpointsView_));
        }

        // Console
        {
            console_ = new newui::TextControl();
            console_->setName("debugConsole");
            console_->setVisible(true);
            console_->inputTraits().setReadOnly(true);
            console_->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBackground));
            tabs_->addTab("Console", makePage("debugConsolePage", {}, console_));
        }

        // The dock: tabs over a one-line status field.
        host_ = new newui::SubView();
        host_->setName("debugPanels");
        host_->setVisible(true);
        auto layout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
        layout->setSpacing(0.0f);
        layout->setPadding(0.0f);
        host_->setLayout(std::move(layout));
        tabs_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        host_->addChild(tabs_);
        status_ = new newui::TextField();
        status_->setName("debugStatus");
        status_->setVisible(true);
        status_->inputTraits().setReadOnly(true);
        status_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(0.0f));
        status_->setBounds(newui::Rect(0, 0, 100, DebugPanels::kStatusHeight));
        host_->addChild(status_);
    }

    void DebugPanels::addWatchFromInput()
    {
        const std::string text = newui::utf16ToUtf8(watchInput_->text());
        if (text.empty())
        {
            return;
        }
        watchInput_->setText(u"");
        debug_.addWatch(text);   // reports back through update()
    }

    // The tree opened or closed a row: load that node's children (or forget it was open) in the controller.
    void DebugPanels::syncExpansion(newui::TreeView& tree, bool watch, VariableTreeModel& model)
    {
        if (syncing_)
        {
            return;
        }
        syncing_ = true;
        bool changed = false;
        newui::TreeController& controller = tree.controller();
        for (std::size_t i = 0; i < controller.visibleCount(); ++i)
        {
            const std::vector<std::size_t> path = controller.pathAt(i);
            const DebugController::VarNode* node = debug_.nodeAt(watch, path);
            if (node == nullptr || !node->var.hasChildren)
            {
                continue;
            }
            if (controller.isExpanded(path) && !node->loaded)
            {
                changed = debug_.expand(watch, path) || changed;
            }
            else if (!controller.isExpanded(path) && node->loaded)
            {
                debug_.collapse(watch, path);
            }
        }
        if (changed)
        {
            model.refresh();
        }
        syncing_ = false;
    }

    void DebugPanels::selectStackRow()
    {
        if (const std::optional<std::size_t> row = stackModel_->rowOf(debug_.selectedFrame()))
        {
            stackView_->setActiveCell(*row, 1);
        }
        else
        {
            stackView_->clearSelection();
        }
    }

    void DebugPanels::setShowExternalCode(bool show)
    {
        updating_ = true;
        stackModel_->setShowExternal(show);
        selectStackRow();
        updating_ = false;
    }

    void DebugPanels::update(const DebugController::Report& report)
    {
        updating_ = true;
        stackModel_->set(report.stack, report.selectedFrame, report.newStop || report.stack.empty());
        selectStackRow();
        watchNote_->setVisible(debug_.selectedLanguage() == "bob");
        breakpointModel_->set(report.breakpoints);
        std::string status = DebugController::stateName(report.state);
        if (report.state == dbg::SessionState::Paused && !report.stop.text.empty())
        {
            status += ": " + report.stop.text;   // a bob trap's
        }
        for (const dbg::StackFrame& frame : report.stack)
        {
            // While it runs, the stack is still the last stop's.
            if (report.state == dbg::SessionState::Paused && frame.index == report.selectedFrame)
            {
                status += "  |  => " + frame.module + "!" + frame.function + "  " + locationText(frame.where);
            }
        }
        status_->inputTraits().setReadOnly(false);
        status_->setText(newui::utf8ToUtf16(status));
        status_->inputTraits().setReadOnly(true);
        localsModel_->refresh();
        watchModel_->refresh();
        updating_ = false;
    }

    void DebugPanels::setConsole(const std::string& text)
    {
        console_->inputTraits().setReadOnly(false);
        console_->setText(newui::utf8ToUtf16(text));
        console_->inputTraits().setReadOnly(true);
    }
}
