#include "CommandRun.h"

#include "../DocumentsController.h"
#include "TerminalModel.h"

#include <DocumentTabs.h>
#include <NativeEditor.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>
#include <stdexcept>
#include <system_error>

namespace codetools
{
    CommandRun::CommandRun(DocumentsController& documents) : documents_(documents)
    {
        connect(documents.onSaved, [this](DocumentsController&, const std::string& path) {
            if (run_.running)
            {
                std::error_code ignored;
                savedHere_[newui::normalizePath(path)] = std::filesystem::last_write_time(std::filesystem::u8path(path), ignored);
            }
            return newui::SyncReturn::Ignored;
        });
    }

    unsigned long long CommandRun::start(TerminalModel& model, const Request& request)
    {
        if (run_.running)
        {
            throw scripting::HostError("a command is already running");
        }
        savedHere_.clear();
        watch_.start(request.options.cwd, request.skippedFolders);   // before the command can change anything
        std::string error;
        if (!model.start(request.options, error))
        {
            watch_.stop();
            throw scripting::HostError(error);
        }
        model_ = &model;
        output_.clear();
        cut_ = false;
        const unsigned long long id = run_.id + 1;
        run_ = scripting::TerminalRun{id, request.command, request.profile, request.options.cwd.u8string(), true, 0, {}};
        if (request.timeoutSeconds > 0)
        {
            newui::RunLoop::current().postDelayed(this, std::chrono::seconds(request.timeoutSeconds), [this, id]() {
                if (run_.id == id)
                {
                    stop("timed out");
                }
                return true;   // once
            });
        }
        return id;
    }

    void CommandRun::stop(const std::string& why)
    {
        if (model_ != nullptr)
        {
            run_.stopped = why;
            model_->close();   // modelEnded()
        }
    }

    void CommandRun::modelEnded(TerminalModel& model, int exitCode)
    {
        if (model_ != &model)
        {
            return;
        }
        if (run_.stopped.empty() && exitCode == build::Process::kKilledExitCode)
        {
            run_.stopped = "stopped by the user";   // the tab closed, or Ctrl+C
        }
        run_.exitCode = exitCode;
        output_ = textOf(model, cut_);
        model_ = nullptr;
        watch_.finish([this, loop = &newui::RunLoop::current()](FolderChanges changes) {
            loop->post(this, [this, changes = std::move(changes)]() mutable { finish(std::move(changes)); });
        });
    }

    void CommandRun::finish(FolderChanges changes)
    {
        const auto savedHere = [this](const FolderChanges::File& file) {
            const auto saved = savedHere_.find(newui::normalizePath(file.path.u8string()));
            std::error_code error;
            return !file.deleted && saved != savedHere_.end() && std::filesystem::last_write_time(file.path, error) == saved->second && !error;
        };
        changes.files.erase(std::remove_if(changes.files.begin(), changes.files.end(), savedHere), changes.files.end());

        // The tabs' own rule: one with unsaved edits asks the user. Those come last: the box holds the IDE up.
        CodeToolsVsix::DocumentTabs& tabs = documents_.tabs();
        newui::FileWatcher::Changes clean;
        newui::FileWatcher::Changes edited;
        for (const FolderChanges::File& file : changes.files)
        {
            const std::optional<std::size_t> tab = tabs.find(file.path.wstring());
            const CodeToolsVsix::NativeEditor* editor = tab ? tabs.editorAt(*tab) : nullptr;
            newui::FileWatcher::Change change;
            change.path = file.path.u8string();
            (editor != nullptr && editor->isDirty() ? edited : clean).push_back(std::move(change));
        }
        tabs.applyDiskChanges(clean);
        run_.running = false;
        onFinished(*this, changes);
        if (!edited.empty())
        {
            newui::RunLoop::current().post(this, [this, edited = std::move(edited)]() { documents_.tabs().applyDiskChanges(edited); });
        }
    }

    std::string CommandRun::output(bool& cut) const
    {
        if (model_ != nullptr)
        {
            return textOf(*model_, cut);
        }
        cut = cut_;
        return output_;
    }

    std::string CommandRun::textOf(const TerminalModel& model, bool& cut)
    {
        const TerminalGrid& grid = model.grid();
        cut = grid.droppedLines() > 0;
        std::string text = grid.text({0, 0}, {grid.lineCount() - 1, grid.size().columns});
        text.erase(text.find_last_not_of(" \r\n") + 1);   // the screen's empty rows
        return text;
    }

    void CommandRun::beforeDestruction()
    {
        watch_.stop();   // it posts here
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        newui::Controller::beforeDestruction();
    }
}
