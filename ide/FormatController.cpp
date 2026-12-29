#include "FormatController.h"

#include "CommandsController.h"
#include "DocumentsController.h"
#include "OutputController.h"

#include <DocumentTabs.h>
#include <Settings.h>

#include <newui/menus.h>
#include <newui/runloop.h>
#include <newui/utils.h>

namespace codetools
{
    using CodeToolsVsix::CppEditor;
    using CodeToolsVsix::FormatAsk;
    using CodeToolsVsix::Settings;

    void FormatController::bind(IdeContext& context)
    {
        context_ = &context;
        for (const auto& [id, selection] : { std::make_pair("edit.formatDocument", false), std::make_pair("edit.formatSelection", true) })
        {
            Command command{ id, [this, selection = selection]() { format(selection); }, [this]() { return canFormat(); } };
            command.key = selection ? newui::vkLetterK : newui::vkLetterF;
            command.keyMask = selection ? newui::kmCtrl : newui::kmShift | newui::kmAlt;
            if (selection)
            {
                command.secondKey = newui::vkLetterF;
                command.secondMask = newui::kmCtrl;
            }
            context.commands->add(withTooltip([this, id = std::string(id)]() { return nameOf(id); }, std::move(command)));
        }
        connect(context.commands->onStateChanged, [this](CommandsController& commands) {
            for (const auto& [item, id] : menu_)
            {
                item->state().setEnabled(commands.enabled(id));
                item->setText(nameOf(id));
            }
            return newui::SyncReturn::Ignored;
        });
        connect(context.documents->onBeforeSave, [this](DocumentsController&, CodeToolsVsix::NativeEditor& editor, const std::wstring& path, std::string& note) {
            if (auto* cpp = dynamic_cast<CppEditor*>(&editor); cpp != nullptr && Settings::instance().getBool(Settings::kFormatOnSave))
            {
                formatForSave(*cpp, path, note);
            }
            return newui::SyncReturn::Handled;
        });
    }

    void FormatController::bindMenu(std::vector<std::pair<newui::MenuItem*, std::string>> items)
    {
        menu_ = std::move(items);
        context_->commands->invalidate();
    }

    FormatAsk FormatController::askFor(const std::wstring& path)
    {
        FormatAsk ask;
        ask.path = path;
        ask.fallbackStyle = newui::wideToUtf8(Settings::instance().getString(Settings::kFormatFallbackStyle));
        return ask;
    }

    CppEditor* FormatController::activeEditor() const
    {
        auto* editor = dynamic_cast<CppEditor*>(context_->documents->tabs().activeEditor());
        return editor != nullptr && editor->textControl() != nullptr ? editor : nullptr;
    }

    bool FormatController::canFormat() const
    {
        const CppEditor* editor = activeEditor();
        return editor != nullptr && !editor->textControl()->inputTraits().isReadOnly() &&
               CodeToolsVsix::formatUnavailable(context_->documents->tabs().activePath()).empty();
    }

    std::string FormatController::nameOf(const std::string& command) const
    {
        const std::string name = context_->commands->title(command);
        const std::string why = activeEditor() != nullptr ? CodeToolsVsix::formatUnavailable(context_->documents->tabs().activePath()) : std::string();
        return why.empty() ? name : name + " (" + why + ")";
    }

    void FormatController::format(bool selection)
    {
        CppEditor* editor = activeEditor();
        if (editor == nullptr)
        {
            return;
        }
        FormatAsk ask = askFor(context_->documents->tabs().activePath());
        if (selection)
        {
            ask.lines = editor->selectedLines();
        }
        if (editor->textControl()->model().length() > CppEditor::kFormatInline)
        {
            context_->status("Formatting...");
            formatInBackground(*editor, ask, false);
            return;
        }
        report(editor->formatNow(ask));
        context_->documents->tabs().refreshTitles();
    }

    void FormatController::report(const CppEditor::FormatReport& report)
    {
        if (!report.ok)
        {
            context_->status(report.message);
            if (!report.noStyle)
            {
                OutputController::append("format: " + report.message);
            }
            return;
        }
        const std::string done = report.changes == 0 ? "Already formatted" : "Formatted: " + std::to_string(report.changes) + (report.changes == 1 ? " change" : " changes");
        context_->status(report.message.empty() ? done : done + "; " + report.message);
    }

    void FormatController::formatForSave(CppEditor& editor, const std::wstring& path, std::string& note)
    {
        if (savingFormatted_ || editor.textControl() == nullptr || !CodeToolsVsix::formatUnavailable(path).empty())
        {
            return;
        }
        if (editor.textControl()->model().length() > CppEditor::kFormatInline)
        {
            formatInBackground(editor, askFor(path), true);
            note = "formatting it, then saving it again";
            return;
        }
        const CppEditor::FormatReport report = editor.formatNow(askFor(path));
        note = report.ok || report.noStyle ? report.message : "not formatted: " + report.message;
    }

    void FormatController::formatInBackground(CppEditor& editor, const FormatAsk& ask, bool save)
    {
        for (auto it = running_.begin(); it != running_.end();)
        {
            const CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
            bool open = false;
            for (std::size_t i = 0; i < tabs.count(); ++i)
            {
                open = open || tabs.editorAt(i) == it->first;
            }
            it = open ? std::next(it) : running_.erase(it);
        }
        const auto running = running_.find(&editor);
        if (running != running_.end())
        {
            running->second.save = running->second.save || save;   // one at a time: a text that changed is said when it is done
            return;
        }
        running_[&editor] = Running{ ask.path, save, newui::ScopedConnection(editor.onFormatted.add([this](CppEditor& sender, const CppEditor::FormatReport& done) {
            newui::RunLoop::current().post(this, [this, editor = &sender, done]() { formatted(*editor, done); });   // not inside its event
            return newui::SyncReturn::Handled;
        })) };
        editor.formatLater(ask);
    }

    void FormatController::formatted(CppEditor& editor, const CppEditor::FormatReport& done)
    {
        const auto found = running_.find(&editor);
        if (found == running_.end())
        {
            return;
        }
        const std::wstring path = found->second.path;
        const bool save = found->second.save;
        running_.erase(found);
        report(done);
        if (save && done.ok && done.changes > 0)
        {
            savingFormatted_ = true;
            context_->documents->saveFile(path);
            savingFormatted_ = false;
        }
        context_->documents->tabs().refreshTitles();
    }
}
