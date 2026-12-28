#include "ToolbarsController.h"

#include "CommandsController.h"
#include "ToolbarTray.h"

#include <newui/controls.h>
#include <newui/models.h>
#include <newui/runloop.h>

#include <optional>
#include <stdexcept>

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
        return {};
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
        for (const ToolbarItem& item : spec.items)
        {
            if (item.kind == ToolbarItem::Kind::Separator)
            {
                tray_.addSeparator(toolbar);
                continue;
            }
            if (item.kind == ToolbarItem::Kind::DropDown)
            {
                addList(toolbar, item.dropDown);
                continue;
            }
            const std::string& id = item.command;
            if (!commands_.has(id))
            {
                missing.push_back(id);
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
            buttons_.push_back(Button{ id, &button, item.readoutText, button.textRole() });
        }
        toolbars_.push_back(&toolbar);
        specs_.push_back(std::move(spec));
        refresh();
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
        for (std::size_t i = 0; i < specs_.size(); ++i)
        {
            tray_.setToolbarShown(*toolbars_[i], !specs_[i].shown || specs_[i].shown());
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
