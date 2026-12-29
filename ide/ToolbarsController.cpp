#include "ToolbarsController.h"

#include "CommandsController.h"
#include "ToolbarTray.h"

#include <newui/controls.h>
#include <newui/menus.h>
#include <newui/models.h>
#include <newui/rootview.h>
#include <newui/runloop.h>

#include <algorithm>
#include <cctype>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace codetools
{
    ToolbarsController::ToolbarsController(CommandsController& commands, ToolbarTray& tray) : commands_(commands), tray_(tray)
    {
        connect(commands_.onStateChanged, [this](CommandsController&) {
            refresh();
            return newui::SyncReturn::Handled;
        });
        connect(tray_.onTooltipWanted, [this](ToolbarTray&, newui::SubView& view, std::string& text) {
            text = tooltipOf(view);
            return newui::SyncReturn::Handled;
        });
        connect(tray_.onMenuWanted, [this](ToolbarTray&, const newui::Point& at) {
            showMenu(at);
            return newui::SyncReturn::Handled;
        });
        connect(tray_.onOverflowClicked, [this](ToolbarTray&, newui::Toolbar& toolbar) {
            showOverflow(toolbar);
            return newui::SyncReturn::Handled;
        });
        commands_.add({ kResetCommand, [this]() {
            setLayout(std::string());
            onLayoutChanged(*this);
        }, [this]() { return !layout().empty(); } });
    }

    // ---- the user's layout ----

    ToolbarLayout ToolbarLayout::parse(const std::string& text)
    {
        ToolbarLayout layout;
        std::istringstream entries(text);
        std::string part;
        while (std::getline(entries, part, ','))
        {
            std::istringstream words(part);
            Entry entry;
            words >> entry.id;
            const bool named = !entry.id.empty() && std::all_of(entry.id.begin(), entry.id.end(), [](unsigned char c) {
                return std::isalnum(c) != 0 || c == '_' || c == '-';
            });
            if (!named || layout.find(entry.id) != nullptr)
            {
                continue;
            }
            std::string word;
            while (words >> word)
            {
                entry.shown = entry.shown && word != "hidden";
                entry.text = entry.text || word == "text";
            }
            layout.entries.push_back(entry);
        }
        return layout;
    }

    std::string ToolbarLayout::format() const
    {
        std::string text;
        for (const Entry& entry : entries)
        {
            text += (text.empty() ? "" : ", ") + entry.id + (entry.text ? " text" : "") + (entry.shown ? "" : " hidden");
        }
        return text;
    }

    ToolbarLayout::Entry* ToolbarLayout::find(const std::string& id)
    {
        const auto found = std::find_if(entries.begin(), entries.end(), [&id](const Entry& entry) { return entry.id == id; });
        return found != entries.end() ? &*found : nullptr;
    }

    const ToolbarLayout::Entry* ToolbarLayout::find(const std::string& id) const
    {
        const auto found = std::find_if(entries.begin(), entries.end(), [&id](const Entry& entry) { return entry.id == id; });
        return found != entries.end() ? &*found : nullptr;
    }

    std::string ToolbarsController::layout() const
    {
        ToolbarLayout standard;
        for (const Bar& bar : bars_)
        {
            standard.entries.push_back({ bar.spec.id });
        }
        const std::string text = layout_.format();
        return text == standard.format() ? std::string() : text;
    }

    void ToolbarsController::setLayout(const std::string& text)
    {
        layout_ = ToolbarLayout::parse(text);
        for (const Bar& bar : bars_)
        {
            if (layout_.find(bar.spec.id) == nullptr)
            {
                layout_.entries.push_back({ bar.spec.id });
            }
        }
        applyLayout();
    }

    std::vector<const ToolbarsController::Bar*> ToolbarsController::barsInOrder() const
    {
        std::vector<const Bar*> order;
        for (const ToolbarLayout::Entry& entry : layout_.entries)
        {
            for (const Bar& bar : bars_)
            {
                if (bar.spec.id == entry.id)
                {
                    order.push_back(&bar);
                }
            }
        }
        return order;
    }

    void ToolbarsController::applyLayout()
    {
        std::vector<newui::Toolbar*> order;
        for (const Bar* bar : barsInOrder())
        {
            order.push_back(bar->view);
        }
        tray_.setToolbarOrder(order);
        for (const Button& button : buttons_)
        {
            if (!button.readout.text && !button.view->icon().empty())
            {
                tray_.setButtonText(*button.view, layout_.find(button.bar)->text ? commands_.title(button.command) : std::string());
            }
        }
        commands_.invalidate();   // the layout's own commands
        refresh();
    }

    void ToolbarsController::changeLayout(const std::string& id, bool ToolbarLayout::Entry::*field)
    {
        ToolbarLayout::Entry* entry = layout_.find(id);
        if (entry == nullptr)
        {
            throw std::runtime_error("ToolbarsController::changeLayout: no toolbar " + id);
        }
        entry->*field = !(entry->*field);
        applyLayout();
        onLayoutChanged(*this);
    }

    // ---- menus ----

    void ToolbarsController::addMenuCommand(newui::MenuItem& menu, const std::string& text, const std::string& command)
    {
        auto* entry = new newui::MenuItem(text);
        entry->state().setEnabled(commands_.enabled(command));
        entry->setChecked(commands_.checked(command).value_or(false));
        entry->setShortcutText(commands_.label(command).shortcut);
        entry->onClick.add([this, command](newui::MenuItem&) {
            newui::RunLoop::current().post(this, [this, command]() { commands_.run(command); });   // after the menu has closed
            return newui::SyncReturn::Handled;
        });
        menu.addChild(entry);
    }

    void ToolbarsController::fillMenu(newui::MenuItem& menu, const char* command)
    {
        for (const Bar* bar : barsInOrder())
        {
            addMenuCommand(menu, bar->spec.title, std::string(command) + "." + bar->spec.id);
        }
    }

    void ToolbarsController::fillToolbarsMenu(newui::MenuItem& menu)
    {
        fillMenu(menu, kShowCommand);
        menu.addChild(newui::MenuItem::Separator());
        auto* text = new newui::MenuItem("Show Text");
        menu.addChild(text);
        fillMenu(*text, kTextCommand);
    }

    void ToolbarsController::bindMenu(newui::MenuItem& item)
    {
        connect(item.onBeforeShow, [this](newui::MenuItem& menu) {
            menu.deleteChildren();
            fillToolbarsMenu(menu);
            return newui::SyncReturn::Handled;
        });
    }

    void ToolbarsController::showMenu(const newui::Point& at)
    {
        if (tray_.rootView() == nullptr)
        {
            return;
        }
        newui::MenuItem menu;
        fillToolbarsMenu(menu);
        menu.addChild(newui::MenuItem::Separator());
        addMenuCommand(menu, "Reset Toolbars", kResetCommand);
        newui::ContextMenu().show(tray_.rootView()->windowHandle(), menu, static_cast<int>(at.x), static_cast<int>(at.y));
    }

    void ToolbarsController::showOverflow(const newui::Toolbar& toolbar)
    {
        const auto bar = std::find_if(bars_.begin(), bars_.end(), [&toolbar](const Bar& b) { return b.view == &toolbar; });
        if (bar == bars_.end() || tray_.rootView() == nullptr)
        {
            return;
        }
        newui::MenuItem menu;
        bool separate = false;
        for (std::size_t i = 0; i < bar->items.size(); ++i)
        {
            const ToolbarItem& item = bar->spec.items[i];
            const newui::SubView* view = bar->items[i];
            if (view == nullptr || view->isVisible())
            {
                separate = separate || (item.kind == ToolbarItem::Kind::Separator && !menu.children().empty());
                continue;
            }
            if (separate)
            {
                menu.addChild(newui::MenuItem::Separator());
                separate = false;
            }
            if (item.kind != ToolbarItem::Kind::DropDown)
            {
                const std::string name = commands_.title(item.command);
                addMenuCommand(menu, item.kind == ToolbarItem::Kind::Readout ? name + ": " + item.readoutText.text() : name, item.command);
                continue;
            }
            auto* list = new newui::MenuItem(item.dropDown.tooltip);
            list->state().setEnabled(!item.dropDown.enabled || item.dropDown.enabled());
            const std::optional<std::size_t> selected = item.dropDown.selected();
            const std::vector<std::string> rows = item.dropDown.rows();
            for (std::size_t row = 0; row < rows.size(); ++row)
            {
                auto* entry = new newui::MenuItem(rows[row]);
                entry->setChecked(selected && *selected == row);
                entry->onClick.add([this, pick = item.dropDown.pick, row](newui::MenuItem&) {
                    newui::RunLoop::current().post(this, [this, pick, row]() {
                        pick(row);
                        commands_.invalidate();
                    });
                    return newui::SyncReturn::Handled;
                });
                list->addChild(entry);
            }
            menu.addChild(list);
        }
        const newui::Point at = tray_.overflowMenuPoint(toolbar);
        newui::ContextMenu().show(tray_.rootView()->windowHandle(), menu, static_cast<int>(at.x), static_cast<int>(at.y));
    }

    std::string ToolbarsController::tooltipOf(const newui::SubView& view) const
    {
        for (const Button& button : buttons_)
        {
            if (button.view == &view)
            {
                return commands_.tooltip(button.command);
            }
        }
        for (const List& list : lists_)
        {
            if (list.view == &view)
            {
                const std::optional<std::size_t> row = list.view->selectedIndex();
                const std::vector<std::string>& rows = list.model->items();
                return list.spec.tooltip + (row && *row < rows.size() ? ": " + rows[*row] : std::string());
            }
        }
        return "More";   // a toolbar's overflow button
    }

    void ToolbarsController::addList(newui::Toolbar& toolbar, const ToolbarDropDown& spec)
    {
        if (!spec.rows || !spec.selected || !spec.pick)
        {
            throw std::runtime_error("ToolbarsController::addList: " + spec.name + " has no rows, selected or pick");
        }
        newui::DropDownList& view = tray_.addDropDown(toolbar, spec.name, spec.width);
        auto* model = new newui::StringListModel();
        view.setModel(model);
        connect(view.onSelectionChanged, [this, pick = spec.pick](newui::DropDownList& list) {
            if (refreshing_ || !list.selectedIndex())
            {
                return newui::SyncReturn::Ignored;
            }
            pick(*list.selectedIndex());
            commands_.invalidate();
            return newui::SyncReturn::Handled;
        });
        lists_.push_back(List{ spec, &view, model });
    }

    std::vector<std::string> ToolbarsController::add(ToolbarSpec spec)
    {
        std::vector<std::string> missing;
        newui::Toolbar& toolbar = tray_.addToolbar("toolbar." + spec.id);
        std::vector<newui::SubView*> items;
        for (const ToolbarItem& item : spec.items)
        {
            if (item.kind == ToolbarItem::Kind::Separator)
            {
                tray_.addSeparator(toolbar);
                items.push_back(nullptr);
                continue;
            }
            if (item.kind == ToolbarItem::Kind::DropDown)
            {
                addList(toolbar, item.dropDown);
                items.push_back(lists_.back().view);
                continue;
            }
            const std::string& id = item.command;
            if (!commands_.has(id))
            {
                missing.push_back(id);
                items.push_back(nullptr);
                continue;
            }
            const bool readout = item.kind == ToolbarItem::Kind::Readout;
            if (readout && !item.readoutText.text)
            {
                throw std::runtime_error("ToolbarsController::add: the read-out " + id + " has no text");
            }
            newui::ToolbarButton& button = tray_.addButton(toolbar, "toolbar." + spec.id + "." + id, readout ? std::string() : commands_.icon(id),
                                                           readout ? item.readoutText.widest : commands_.title(id));
            connect(button.onClick, [this, id](newui::Control&) {
                // After the click: a command may open a dialog, or change what the toolbar shows.
                newui::RunLoop::current().post(this, [this, id]() {
                    commands_.run(id);
                    refresh();
                });
                return newui::SyncReturn::Handled;
            });
            items.push_back(&button);
            buttons_.push_back(Button{ id, spec.id, &button, item.readoutText, button.textRole() });
        }
        const std::string id = spec.id;
        if (layout_.find(id) == nullptr)
        {
            layout_.entries.push_back({ id });
        }
        Command show{ std::string(kShowCommand) + "." + id, [this, id]() { changeLayout(id, &ToolbarLayout::Entry::shown); } };
        show.checked = [this, id]() { return layout_.find(id)->shown; };
        Command text{ std::string(kTextCommand) + "." + id, [this, id]() { changeLayout(id, &ToolbarLayout::Entry::text); } };
        text.checked = [this, id]() { return layout_.find(id)->text; };
        commands_.add(std::move(show));
        commands_.add(std::move(text));
        commands_.setLabel(std::string(kShowCommand) + "." + id, "View: Show or Hide the " + spec.title + " Toolbar");
        commands_.setLabel(std::string(kTextCommand) + "." + id, "View: Text on the " + spec.title + " Toolbar");
        bars_.push_back(Bar{ std::move(spec), &toolbar, std::move(items) });
        applyLayout();
        return missing;
    }

    void ToolbarsController::refresh()
    {
        for (const Button& button : buttons_)
        {
            const bool enabled = commands_.enabled(button.command);
            if (button.view->isEnabled() != enabled)
            {
                button.view->setEnabled(enabled);
                button.view->redraw();
            }
            const std::optional<bool> checked = commands_.checked(button.command);
            if (checked && (!button.view->isToggleButton() || button.view->isChecked() != *checked))
            {
                button.view->setToggleButton(true);
                button.view->setChecked(*checked);
                button.view->redraw();
            }
        }
        for (const Button& button : buttons_)
        {
            if (!button.readout.text)
            {
                continue;
            }
            const std::string text = button.readout.text();
            const std::string role = button.readout.alarm && button.readout.alarm() ? "ErrorText" : button.textRole;
            if (button.view->text() != text || button.view->textRole() != role)
            {
                button.view->setText(text);
                button.view->setTextRole(role);
                button.view->redraw();
            }
        }
        refreshing_ = true;
        for (const List& list : lists_)
        {
            const bool enabled = !list.spec.enabled || list.spec.enabled();
            if (list.view->isEnabled() != enabled)
            {
                list.view->setEnabled(enabled);
                list.view->redraw();
            }
            const std::vector<std::string> rows = list.spec.rows();
            if (rows != list.model->items())
            {
                list.model->clear();
                for (const std::string& row : rows)
                {
                    list.model->addItem(row);
                }
            }
            list.view->setSelectedIndex(list.spec.selected());
        }
        refreshing_ = false;
        for (const Bar& bar : bars_)
        {
            tray_.setToolbarShown(*bar.view, layout_.find(bar.spec.id)->shown && (!bar.spec.shown || bar.spec.shown()));
        }
    }

    void ToolbarsController::beforeDestruction()
    {
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        newui::Controller::beforeDestruction();
    }
}
