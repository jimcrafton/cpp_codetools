#include "DebugPanels.h"

#include "PaintUtils.h"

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

        // A vertical page: the given view (scrollable) fills it, optionally under a header view.
        newui::SubView* makePage(const char* name, newui::SubView* header, newui::SubView* body)
        {
            auto* page = new newui::SubView();
            page->setName(name);
            page->setVisible(true);
            auto layout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
            layout->setSpacing(0.0f);
            layout->setPadding(0.0f);
            page->setLayout(std::move(layout));
            if (header != nullptr)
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

    void StackTableModel::set(std::vector<dbg::StackFrame> frames)
    {
        frames_ = std::move(frames);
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
        if (!rowKey(key, row, column) || row >= frames_.size())
        {
            return std::any();
        }
        const dbg::StackFrame& frame = frames_[row];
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
                return "data, " + std::to_string(bp.size) + " bytes";
            }
            return locationText(bp.requested);
        case 1:
            return bp.condition.empty() ? std::string("none") : bp.condition;
        case 2:
            if (bp.pending)
            {
                return std::string("pending");
            }
            return bp.kind == dbg::BreakpointKind::Data ? std::string("bound") : locationText(bp.bound);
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
                    paintGlyph(ctx, row.left() + indent + newui::kTreeGlyphWidth * 0.5,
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

        private:
            static void paintGlyph(BLContext& ctx, double cx, double cy, double size, bool expanded, const newui::Color& color)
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
        };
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

        auto makeTable = [](const char* name, std::unique_ptr<newui::TableModel> model)
        {
            auto* table = new newui::TableView();
            table->setName(name);
            table->setVisible(true);
            table->controller().setRowHeaderWidth(0.0f);
            table->controller().setColumnWidth(0, 200.0f);
            table->setModel(std::move(model));
            return table;
        };

        // Call Stack
        {
            auto model = std::make_unique<StackTableModel>();
            stackModel_ = model.get();
            stackView_ = makeTable("debugStack", std::move(model));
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
                if (row >= stackModel_->frames().size() || row == debug_.selectedFrame())
                {
                    return newui::SyncReturn::Ignored;
                }
                debug_.selectFrame(stackModel_->frames()[row].index);   // reports back through update()
                return newui::SyncReturn::Handled;
            });
            tabs_->addTab("Call Stack", makePage("debugStackPage", nullptr, stackView_));
        }

        auto makeTree = [this](const char* name, bool watch, VariableTreeModel*& modelOut)
        {
            auto* tree = new newui::TreeView();
            tree->setName(name);
            tree->setVisible(true);
            tree->setController(std::make_unique<VariableTreeController>());
            auto model = std::make_unique<VariableTreeModel>(debug_, watch);
            modelOut = model.get();
            tree->setModel(std::move(model));
            tree->controller().onDataChanged.add([this, tree, watch, &modelOut](newui::TreeController&)
            {
                syncExpansion(*tree, watch, *modelOut);
                return newui::SyncReturn::Ignored;
            });
            return tree;
        };

        // Locals
        localsView_ = makeTree("debugLocals", false, localsModel_);
        tabs_->addTab("Locals", makePage("debugLocalsPage", nullptr, localsView_));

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
            tabs_->addTab("Watch", makePage("debugWatchPage", watchInput_, watchView_));
        }

        // Breakpoints
        {
            auto model = std::make_unique<BreakpointTableModel>();
            breakpointModel_ = model.get();
            breakpointsView_ = makeTable("debugBreakpoints", std::move(model));
            breakpointsView_->controller().setColumnWidth(0, 220.0f);
            breakpointsView_->controller().setColumnWidth(1, 200.0f);
            breakpointsView_->controller().setColumnWidth(2, 200.0f);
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
                if (vk != newui::vkDelete || !breakpointsView_->hasActiveCell())
                {
                    return newui::SyncReturn::Ignored;
                }
                const std::size_t row = breakpointsView_->activeRow();
                if (row < breakpointModel_->breakpoints().size())
                {
                    debug_.removeBreakpoint(breakpointModel_->breakpoints()[row].id);
                    return newui::SyncReturn::Handled;
                }
                return newui::SyncReturn::Ignored;
            });
            tabs_->addTab("Breakpoints", makePage("debugBreakpointsPage", nullptr, breakpointsView_));
        }

        // Console
        {
            console_ = new newui::TextControl();
            console_->setName("debugConsole");
            console_->setVisible(true);
            console_->inputTraits().setReadOnly(true);
            console_->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBackground));
            tabs_->addTab("Console", makePage("debugConsolePage", nullptr, console_));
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
        const std::string text = newui::wideToUtf8(watchInput_->text());
        if (text.empty())
        {
            return;
        }
        watchInput_->setText(L"");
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

    void DebugPanels::update(const DebugController::Report& report)
    {
        updating_ = true;
        stackModel_->set(report.stack);
        if (report.stack.empty())
        {
            stackView_->clearSelection();
        }
        else
        {
            for (std::size_t i = 0; i < report.stack.size(); ++i)
            {
                if (report.stack[i].index == report.selectedFrame)
                {
                    stackView_->setActiveCell(i, 1);
                }
            }
        }
        breakpointModel_->set(report.breakpoints);
        std::string status = DebugController::stateName(report.state);
        for (const dbg::StackFrame& frame : report.stack)
        {
            if (frame.index == report.selectedFrame)
            {
                status += "  |  => " + frame.module + "!" + frame.function + "  " + locationText(frame.where);
            }
        }
        status_->inputTraits().setReadOnly(false);
        status_->setText(newui::utf8ToWide(status));
        status_->inputTraits().setReadOnly(true);
        localsModel_->refresh();
        watchModel_->refresh();
        updating_ = false;
    }

    void DebugPanels::setConsole(const std::string& text)
    {
        console_->inputTraits().setReadOnly(false);
        console_->setText(newui::utf8ToWide(text));
        console_->inputTraits().setReadOnly(true);
    }
}
