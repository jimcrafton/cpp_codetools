#include "ChangesController.h"

#include "../ClaudeController.h"
#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "GitController.h"
#include "GitDiffController.h"
#include "GitModel.h"

#include <ProjectExplorer.h>

#include <newui/dialogs.h>
#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/menus.h>
#include <newui/panel.h>
#include <newui/runloop.h>
#include <newui/utils.h>

namespace codetools
{
    using CodeToolsVsix::ProjectExplorer;

    namespace
    {
        constexpr const char* kPrompt =
            "Write a commit message for the staged changes in the context below. Answer with the message only: no introduction, no quotes, no "
            "code fence. The first line says what the change does, in the imperative, in at most 72 characters. If it helps, a blank line and "
            "a short body follow. Don't commit, and don't run or change anything.";
    }

    void ChangesController::bind(IdeContext& context, GitController& git, GitDiffController& diffs, ExplorerController& explorer, ClaudeController& claude,
                                 RepositoryModel& repository)
    {
        context_ = &context;
        git_ = &git;
        diffs_ = &diffs;
        claude_ = &claude;
        auto* dockPanel = new newui::Panel(kPanel, "Changes", newui::PanelBody::Fill);
        body_ = new GitPanel(git.model(), repository);
        body_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        dockPanel->body().addChild(body_);
        panel_ = &body_->changes();
        connect(body_->onFreeing(), [this](newui::Component&) {
            body_ = nullptr;
            panel_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(panel_->onAction, [this](ChangesPanel&, ChangesPanel::Action action) {
            act(action);
            return newui::SyncReturn::Handled;
        });
        newui::PanelSpec spec;
        spec.id = kPanel;
        spec.title = "Changes";
        spec.side = newui::DockSide::Left;
        spec.panel = dockPanel;
        context.docks->add(spec);
        context.commands->add(mcpSafe({ "view.changes", [this]() {
            show();
            if (panel_ != nullptr)
            {
                panel_->takeFocus();
            }
        } }));
        connect(claude.onTurnEnded, [this](ClaudeController&, const std::string& text) {
            if (writing_)
            {
                newui::RunLoop::current().post(this, [this, text]() { messageWritten(text); });
            }
            return newui::SyncReturn::Ignored;
        });
        bindExplorer(explorer);
    }

    void ChangesController::show()
    {
        context_->docks->showPanel(kPanel);
        if (body_ != nullptr)
        {
            body_->show(GitPanel::View::Changes);
        }
    }

    void ChangesController::shutdown()
    {
        if (context_ != nullptr)
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void ChangesController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void ChangesController::bindExplorer(ExplorerController& explorer)
    {
        connect(explorer.explorer()->onFileMenu, [this](ProjectExplorer&, const std::string& path, std::vector<ProjectExplorer::FileMenuEntry>& entries) {
            const GitModel& model = git_->model();
            const std::string relative = model.ready() ? model.relative(path) : std::string();
            const git::StatusEntry* entry = relative.empty() ? nullptr : model.entryOf(relative);
            if (relative.empty() || (entry != nullptr && entry->ignored))
            {
                return newui::SyncReturn::Ignored;
            }
            if (entry == nullptr)   // as it was committed
            {
                entries.push_back({ "history", "&History" });
                return newui::SyncReturn::Handled;
            }
            entries.push_back({ "diff", "Changes Since Last &Commit" });
            if (entry->conflicted)
            {
                entries.insert(entries.end() - 1, { "conflicts", "Show C&onflicts" });
                entries.push_back({ "stage", "&Stage" });
            }
            else if (entry->isUnstaged())
            {
                entries.push_back({ "diffStaging", "Changes Not S&taged Yet" });
                entries.push_back({ "stage", "&Stage" });
            }
            if (entry->isStaged())
            {
                entries.push_back({ "unstage", "&Unstage" });
            }
            if (entry->isUnstaged() && !entry->conflicted)
            {
                entries.push_back({ "discard", "&Discard Changes..." });
            }
            entries.push_back({ "history", "&History" });
            return newui::SyncReturn::Handled;
        });
        connect(explorer.explorer()->onFileMenuPicked, [this](ProjectExplorer&, const std::string& path, const std::string& id) {
            const std::string relative = git_->model().ready() ? git_->model().relative(path) : std::string();
            if (relative.empty())
            {
                return newui::SyncReturn::Ignored;
            }
            if (id == "diff" || id == "diffStaging")
            {
                diffs_->show(relative, id == "diff" ? DiffKind::Committed : DiffKind::Unstaged);
            }
            else if (id == "conflicts")
            {
                onOpenConflicts(*this, relative);
            }
            else if (id == "history")
            {
                onHistory(*this, relative);
            }
            else if (id == "stage")
            {
                diffs_->stage({ relative });
            }
            else if (id == "unstage")
            {
                diffs_->unstage({ relative });
            }
            else if (id == "discard")
            {
                diffs_->discard({ relative });
            }
            return newui::SyncReturn::Handled;
        });
    }

    void ChangesController::act(ChangesPanel::Action action)
    {
        using Action = ChangesPanel::Action;
        const std::optional<ChangeRow> row = panel_ != nullptr ? panel_->selected() : std::nullopt;
        switch (action)
        {
        case Action::Diff:
            if (row && row->state == git::FileState::Conflicted)
            {
                onOpenConflicts(*this, row->file);
            }
            else if (row)
            {
                diffs_->show(row->file, row->staged ? DiffKind::Staged : DiffKind::Unstaged);
            }
            break;
        case Action::Stage:
            if (row)
            {
                row->staged ? diffs_->unstage({ row->file }) : diffs_->stage({ row->file });
            }
            break;
        case Action::Discard:
            if (row && !row->staged)
            {
                diffs_->discard({ row->file });
            }
            break;
        case Action::StageAll:
            diffs_->stageAll();
            break;
        case Action::UnstageAll:
            git_->act({ "Unstage all", { { { "reset", "-q" } } }, true });
            break;
        case Action::CommitStaged:
            commit(false);
            break;
        case Action::CommitAll:
            commit(true);
            break;
        case Action::GiveUpMerge:
            onGiveUpMerge(*this);
            break;
        case Action::WriteMessage:
            writeMessage();
            break;
        case Action::AmendChanged:
            loadAmended();
            break;
        case Action::Menu:
            if (row)
            {
                showMenu(*row);
            }
            break;
        }
    }

    void ChangesController::showMenu(const ChangeRow& row)
    {
        auto* menu = createOwned<newui::MenuItem>();
        const auto add = [this, menu](const std::string& label, std::function<void()> run) {
            menu->addChild(new newui::MenuItem(label))->onClick.add([this, run](newui::MenuItem&) {
                newui::RunLoop::current().post(this, run);   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        };
        add("&Open File", [this, file = git_->model().absolute(row.file)]() { context_->documents->open(newui::utf8ToWide(file)); });
        const bool conflicted = row.state == git::FileState::Conflicted;
        add(conflicted ? "Show &Conflicts" : "Show &Diff", [this]() { act(ChangesPanel::Action::Diff); });
        if (conflicted)
        {
            add("Open &Merge Editor", [this, file = row.file]() { onOpenMerge(*this, file); });
        }
        add(conflicted ? "Changes &Since Last Commit" : "Changes Since Last &Commit", [this, file = row.file]() { diffs_->show(file, DiffKind::Committed); });
        add("Histor&y", [this, file = row.file]() { onHistory(*this, file); });
        add(row.staged ? "&Unstage" : "&Stage", [this]() { act(ChangesPanel::Action::Stage); });
        if (!row.staged && !conflicted)
        {
            add("Discard C&hanges...", [this]() { act(ChangesPanel::Action::Discard); });
        }
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu popup;
        popup.show(context_->frame->rootView().windowHandle(), *menu, at.x, at.y);
        menu->free();
    }

    void ChangesController::commit(bool all)
    {
        const std::string message = panel_->message();
        const bool amend = panel_->amend();
        if (message.empty() && !amend)
        {
            git_->say("Write a message for the commit first");
            return;
        }
        if (all && context_->documents->unsavedCount() > 0)
        {
            const newui::DialogResult answer = newui::Dialog::showMessageBox(context_->frame->frameHandle(),
                "Some open files have unsaved changes. Save them first? What isn't saved isn't committed.", "Commit All",
                newui::MessageBoxButtons::YesNoCancel, newui::MessageBoxIcon::Question);
            if (answer == newui::DialogResult::Cancel || (answer == newui::DialogResult::Yes && !context_->documents->saveAll()))
            {
                return;
            }
        }
        GitAction action;
        action.name = amend ? "Amend" : "Commit";
        if (all)
        {
            action.steps.push_back({ { "add", "-A" } });
        }
        GitAction::Step step;
        step.args = { "commit" };
        if (amend)
        {
            step.args.push_back("--amend");
        }
        if (message.empty())
        {
            step.args.push_back("--no-edit");
        }
        else
        {
            step.args.insert(step.args.end(), { "-F", "-" });
            step.input = message + "\n";
        }
        action.steps.push_back(std::move(step));
        git_->act(std::move(action), [this, message](bool ok, const std::string&) {
            if (ok && panel_ != nullptr && panel_->message() == message)
            {
                amended_.clear();
                panel_->setMessage("");
                panel_->setAmend(false);
            }
        });
    }

    void ChangesController::loadAmended()
    {
        if (panel_ == nullptr)
        {
            return;
        }
        if (!panel_->amend())
        {
            if (!amended_.empty() && panel_->message() == amended_)
            {
                panel_->setMessage("");   // it was only for the amend
            }
            amended_.clear();
            return;
        }
        if (!panel_->message().empty())
        {
            return;
        }
        git_->read<std::string>(this, [](git::Client& client) {
            const git::Output output = client.query({ "log", "-1", "--format=%B" });
            return output.ok() ? output.out.substr(0, output.out.find_last_not_of("\r\n") + 1) : std::string();
        }, [this](std::string message) {
            if (panel_ != nullptr && panel_->amend() && panel_->message().empty())
            {
                panel_->setMessage(message);
                amended_ = panel_->message();
            }
        });
    }

    void ChangesController::writeMessage()
    {
        if (writing_)
        {
            return;
        }
        git_->read<std::string>(this, [](git::Client& client) {
            std::vector<std::string> args = git::diffArguments();
            args.insert(args.end(), { "--cached", "--stat", "--patch" });
            const git::Output output = client.query(args);
            return output.ok() ? output.out : std::string();
        }, [this](std::string diff) {
            if (diff.empty() || panel_ == nullptr || writing_)
            {
                git_->say("Nothing is staged to describe");
                return;
            }
            // A file's bytes may not be UTF-8, which the panel's protocol needs: what is not is replaced.
            const claudepanel::Chip chip = claudepanel::ContextChips::stagedDiff(newui::wideToUtf8(newui::utf8ToWide(diff)));
            context_->docks->showPanel("claude");
            writing_ = claude_->ask(kPrompt, { chip });
            panel_->setWriting(writing_);
        });
    }

    void ChangesController::messageWritten(const std::string& answer)
    {
        if (!writing_)
        {
            return;
        }
        writing_ = false;
        if (panel_ == nullptr)
        {
            return;
        }
        panel_->setWriting(false);
        std::string text = answer;
        const std::size_t open = text.find("```");
        if (open != std::string::npos)
        {
            // In a fence all the same.
            const std::size_t from = text.find('\n', open);
            const std::size_t end = from == std::string::npos ? std::string::npos : text.find("```", from);
            text = end != std::string::npos ? text.substr(from + 1, end - from - 1) : text;
        }
        if (text.find_first_not_of(" \t\r\n") == std::string::npos)
        {
            git_->say("Claude wrote no message");
            return;
        }
        show();
        panel_->setMessage(text);
        panel_->setMessage(panel_->message());
        git_->say("Claude's message is in the Changes panel: read it, then commit");
    }
}
