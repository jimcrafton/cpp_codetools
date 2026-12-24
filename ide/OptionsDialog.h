#pragma once

#include "OptionsCatalog.h"
#include "terminal/CommandMatch.h"

#include <newui/delegate.h>

#include <newui/controls.h>
#include <newui/dialogs.h>

#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace codetools
{
    // Tools > Options (docs/ide-plan.md I-1). A tree of OptionsCatalog groups, one row per setting; Apply and OK write the
    // changes into the settings file, keeping what the user wrote there. The chrome is Resources/options.newui, each row
    // Resources/optionrow.newui.
    class FontsColorsPage;

    class OptionsDialog : public newui::Dialog
    {
    public:
        OptionsDialog();
        ~OptionsDialog() override;

        // The file changes are written to. Call before showModal().
        void setSettingsPath(std::filesystem::path path) { path_ = std::move(path); }
        // The commands listed under Claude > Commands, each with Remove. Call before showModal().
        void setAllowedCommands(const std::vector<AllowedCommand>& commands);
        // Remove was clicked: at once, not with OK.
        newui::Delegate<OptionsDialog, const AllowedCommand&> onCommandRemoved;
        // Runs after the file was written, so the IDE can load it now rather than when the watcher fires.
        std::function<void()> onApplied;
        // True when the dialog closed so the file could be opened in an editor.
        bool openFileRequested() const { return openFile_; }

    private:
        struct Row
        {
            const OptionDef* option = nullptr;
            newui::Toggle* toggle = nullptr;
            newui::TextField* number = nullptr;
            newui::DropDownList* choice = nullptr;
            newui::Label* valueText = nullptr;
            newui::Label* reset = nullptr;
            float height = 0.0f;
        };

        // An allowed command as a row: a note, whose reset link says Remove.
        struct CommandRow
        {
            AllowedCommand command;
            std::string key;
            OptionDef option;   // refers to key
        };

        static constexpr float kRemoveWidth = 64.0f;
        static constexpr float kRowHeight = 72.0f;
        static constexpr float kHeadingHeight = 26.0f;
        static constexpr float kBarWidth = 16.0f;
        static constexpr float kTextFieldWidth = 320.0f;   // a Text option's field

        void fillTree();
        void showGroup(const std::string& path);
        // The option rows, or the Fonts and Colors page in their place.
        void showPage(bool fontsAndColors);
        const CommandRow* commandRowOf(const OptionDef& option) const;   // null: a setting's
        void removeCommand(const AllowedCommand& command);
        void showRows(const std::vector<const OptionDef*>& options, bool headings);
        void clearRows();
        Row makeRow(const OptionDef& option, bool heading);
        void fillRow(Row& row);
        void fitRows();

        // The value the row shows: an unapplied edit, else what Settings holds now.
        std::wstring valueOf(const OptionDef& option) const;
        std::wstring savedValueOf(const OptionDef& option) const;
        void edit(const OptionDef& option, const std::wstring& value);
        std::vector<OptionChange> changes() const;
        void updateStatus();
        // Writes the changes; false (and the problem in the status line) when they could not be written.
        bool apply();

        std::filesystem::path path_;
        bool openFile_ = false;
        bool filling_ = false;
        std::string group_;
        std::string message_;
        std::map<const OptionDef*, std::wstring> edits_;
        std::vector<Row> rows_;
        std::deque<CommandRow> commands_;   // rows_ point into it
        std::map<std::vector<std::size_t>, std::string> treeGroups_;   // tree path -> group path
        // Owned by the dialog's view tree.
        newui::TextField* search_ = nullptr;
        newui::TreeView* tree_ = nullptr;
        newui::Label* title_ = nullptr;
        newui::Label* subtitle_ = nullptr;
        newui::ScrollView* scroll_ = nullptr;
        newui::SubView* rowsView_ = nullptr;
        newui::Label* status_ = nullptr;
        newui::Button* applyButton_ = nullptr;
        FontsColorsPage* fontsColors_ = nullptr;
    };
}
