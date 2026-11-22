#pragma once

#include "DebugController.h"

#include <newui/controls.h>
#include <newui/dialogs.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // What the Launch dialog remembers between uses (kept by the caller, in memory).
    struct DebugLaunchChoice
    {
        std::filesystem::path exe;
        std::string args;
        std::filesystem::path cwd;   // empty: the exe's folder
        std::string symbolPath;      // empty: engine default
    };

    // Why `exe` can't be launched; empty when it can.
    std::string checkLaunchExe(const std::filesystem::path& exe);

    // Start Debugging: exe, arguments, working folder, symbol path. Chrome is Resources/debuglaunch.newui
    // (Bundle::loadDialog); this class finds the named nodes and wires them. Values are captured into
    // choice() when Start is pressed - the controls are freed before showModal() returns.
    class DebugLaunchDialog : public newui::Dialog
    {
    public:
        DebugLaunchDialog();

        // Seeds the fields; call before showModal().
        void setContext(const DebugLaunchChoice& previous);
        // Browse button: returns the chosen exe (empty = cancelled). Unset hides nothing, the button just does nothing.
        void setBrowseHandler(std::function<std::filesystem::path()> handler) { browse_ = std::move(handler); }

        bool accept();
        void cancel();

        const std::optional<DebugLaunchChoice>& choice() const { return choice_; }
        const std::string& hint() const { return hint_; }
        bool canStart() const { return canStart_; }

        newui::TextField* exeField() const { return exeField_; }
        newui::TextField* argsField() const { return argsField_; }
        newui::TextField* cwdField() const { return cwdField_; }
        newui::TextField* symbolsField() const { return symbolsField_; }
        newui::Label* hintLabel() const { return hintLabel_; }
        newui::Button* startButton() const { return startButton_; }
        newui::Button* cancelButton() const { return cancelButton_; }
        newui::Button* browseButton() const { return browseButton_; }

    private:
        void buildChrome();
        void refreshHint();
        void setFieldText(newui::TextField* field, const std::string& text);

        bool settingFields_ = false;
        std::string hint_;
        bool canStart_ = false;
        std::optional<DebugLaunchChoice> choice_;
        std::function<std::filesystem::path()> browse_;

        newui::TextField* exeField_ = nullptr;
        newui::TextField* argsField_ = nullptr;
        newui::TextField* cwdField_ = nullptr;
        newui::TextField* symbolsField_ = nullptr;
        newui::Label* hintLabel_ = nullptr;
        newui::Button* startButton_ = nullptr;
        newui::Button* cancelButton_ = nullptr;
        newui::Button* browseButton_ = nullptr;
    };

    struct DebugAttachChoice
    {
        std::uint32_t pid = 0;
        std::string symbolPath;
    };

    // Attach to Process: a filterable process list plus a symbol path. Chrome is Resources/debugattach.newui.
    class DebugAttachDialog : public newui::Dialog
    {
    public:
        DebugAttachDialog();

        // Seeds the symbol path and loads the process list; call before showModal().
        void setContext(const std::string& symbolPath);
        // Re-reads the process list (the filter box is applied).
        void refresh();

        bool accept();
        void cancel();

        const std::optional<DebugAttachChoice>& choice() const { return choice_; }
        const std::string& hint() const { return hint_; }
        bool canAttach() const { return canAttach_; }
        // The rows currently listed (after the filter), for tests.
        const std::vector<DebugController::ProcessEntry>& processes() const { return processes_; }
        // Selects a listed row as a click would.
        void selectRow(std::size_t index);

        newui::TextField* filterField() const { return filterField_; }
        newui::TextField* symbolsField() const { return symbolsField_; }
        newui::ListView* processList() const { return processList_; }
        newui::Label* hintLabel() const { return hintLabel_; }
        newui::Button* attachButton() const { return attachButton_; }
        newui::Button* cancelButton() const { return cancelButton_; }
        newui::Button* refreshButton() const { return refreshButton_; }

    private:
        void buildChrome();
        void refreshHint();

        std::vector<DebugController::ProcessEntry> processes_;
        std::string hint_;
        bool canAttach_ = false;
        std::optional<DebugAttachChoice> choice_;

        newui::TextField* filterField_ = nullptr;
        newui::TextField* symbolsField_ = nullptr;
        newui::ListView* processList_ = nullptr;
        newui::Label* hintLabel_ = nullptr;
        newui::Button* attachButton_ = nullptr;
        newui::Button* cancelButton_ = nullptr;
        newui::Button* refreshButton_ = nullptr;
    };
}
