#include "RepositoryController.h"

#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../QuickPickModel.h"
#include "BranchController.h"
#include "ChangesController.h"
#include "GitController.h"
#include "GitDiffController.h"
#include "GitModel.h"
#include "GitPanel.h"
#include "HistoryController.h"
#include "RepositoryView.h"
#include "SshKeyController.h"

#include <paths/paths.h>

#include <windows.h>
#include <shellapi.h>

#include <newui/clipboardmgr.h>
#include <newui/dialogs.h>
#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/menus.h>
#include <newui/runloop.h>
#include <newui/textinputdialog.h>
#include <newui/utils.h>

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <iterator>

namespace codetools
{
    namespace fs = std::filesystem;
    using Kind = RepositoryRow::Kind;

    namespace
    {
        std::string trimmed(const std::string& text)
        {
            const std::size_t first = text.find_first_not_of(" \t\r\n");
            return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
        }
    }

    void ComparePicker::set(const std::string& title, std::vector<git::ComparedFile> files)
    {
        title_ = title;
        files_ = std::move(files);
    }

    void ComparePicker::start(QuickPickModel& model)
    {
        std::vector<QuickPickItem> items;
        for (std::size_t i = 0; i < files_.size(); ++i)
        {
            QuickPickItem item;
            item.text = files_[i].path;
            item.nameAt = files_[i].path.rfind('/') + 1;   // npos + 1: 0
            item.detail = git::stateName(files_[i].state);
            item.kind = "file";
            item.id = std::to_string(i);
            items.push_back(std::move(item));
        }
        model.add(std::move(items));
    }

    void ComparePicker::picked(const QuickPickItem& item)
    {
        const std::size_t at = static_cast<std::size_t>(std::strtoull(item.id.c_str(), nullptr, 10));
        if (at < files_.size())
        {
            diffs_->showCompared(files_[at], title_);
        }
    }

    RepositoryController::RepositoryController() : picker_(diffs_) {}

    RepositoryModel& RepositoryController::model()
    {
        if (model_ == nullptr)
        {
            model_ = createOwned<RepositoryModel>();
        }
        return *model_;
    }

    void RepositoryController::bind(IdeContext& context, GitController& git, GitDiffController& diffs, HistoryController& history, BranchController& branches, ChangesController& changes,
                                    QuickPickController& quickPick, SshKeyController& sshKeys)
    {
        context_ = &context;
        git_ = &git;
        diffs_ = &diffs;
        history_ = &history;
        branches_ = &branches;
        quickPick_ = &quickPick;
        sshKeys_ = &sshKeys;
        panel_ = &changes.panel();
        model();
        connect(panel_->onFreeing(), [this](newui::Component&) {
            panel_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(panel_->onViewChanged, [this](GitPanel&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(panel_->repository().onCommand, [this](RepositoryView&, const std::string& command) {
            context_->commands->run(command);
            return newui::SyncReturn::Handled;
        });
        connect(panel_->repository().onAction, [this](RepositoryView&, RepositoryView::Action action, const RepositoryRow& row, const newui::Point& at) {
            if (!git_->model().ready())
            {
                return newui::SyncReturn::Ignored;
            }
            switch (action)
            {
            case RepositoryView::Action::Add:
                add(row.kind);
                break;
            case RepositoryView::Action::Open:
                open(row);
                break;
            case RepositoryView::Action::Menu:
                showMenu(row, at);
                break;
            }
            return newui::SyncReturn::Handled;
        });
        connect(changes.onGiveUpMerge, [this](ChangesController&) {
            giveUpMerge();
            return newui::SyncReturn::Handled;
        });
        for (auto* changed : { &git.onStatusRead, &git.onCommittedChanged })
        {
            connect(*changed, [this](GitController&) {
                refresh();
                return newui::SyncReturn::Ignored;
            });
        }
        addCommands();
    }

    void RepositoryController::addCommands()
    {
        const auto idle = [this]() { return git_->model().ready() && git_->model().action().empty(); };
        context_->commands->add(mcpSafe({ "view.repository", [this]() {
            context_->docks->showPanel(ChangesController::kPanel);
            if (panel_ != nullptr)
            {
                panel_->show(GitPanel::View::Repository);
            }
        } }));
        const auto command = [this, idle](const char* id, std::function<void()> run) { context_->commands->add(userOnly({ id, std::move(run), idle })); };
        command("git.stash", [this]() { stash(); });
        command("git.createTag", [this]() { createTag(); });
        command("git.addRemote", [this]() { addRemote(); });
        command("git.addWorktree", [this]() { addWorktree(); });
    }

    void RepositoryController::shutdown()
    {
        if (context_ != nullptr)
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void RepositoryController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void RepositoryController::refresh()
    {
        const std::uint64_t asked = ++question_;
        if (!git_->model().ready())
        {
            model_->clear();
            return;
        }
        if (panel_ == nullptr || panel_->view() != GitPanel::View::Repository)
        {
            return;
        }
        git_->read<git::RepositoryInfo>(this, [before = model_->ready() ? model_->info() : git::RepositoryInfo()](git::Client& client) { return git::readRepository(client, &before); }, [this, asked](git::RepositoryInfo info) {
            if (asked == question_ && git_->client() != nullptr)
            {
                model_->set(std::move(info), git_->client()->isThere() ? git_->client()->repository().there.root : git_->model().root().u8string(), git_->client()->trusted(), static_cast<std::int64_t>(std::time(nullptr)));
            }
        });
    }

    void RepositoryController::run(const std::string& name, std::vector<std::string> args)
    {
        git_->act({ name, { { std::move(args) } } });
    }

    bool RepositoryController::confirm(const std::string& question, const std::string& title) const
    {
        return newui::Dialog::showMessageBox(context_->frame->frameHandle(), question, title, newui::MessageBoxButtons::YesNo,
                                             newui::MessageBoxIcon::Question) == newui::DialogResult::Yes;
    }

    bool RepositoryController::settled(const std::string& what) const
    {
        return context_->documents->unsavedCount() == 0 ||
               confirm("Some open files have unsaved changes, which stay in their tabs over what git puts on the disk. " + what + " all the same?", "Unsaved Changes");
    }

    bool RepositoryController::askName(const std::string& title, const std::string& message, std::string& name) const
    {
        std::u16string text = newui::utf8ToUtf16(name);
        if (!newui::TextInputDialog::ask(context_->frame, title, message, text))
        {
            return false;
        }
        name = trimmed(newui::utf16ToUtf8(text));
        if (!git::isPlainName(name))
        {
            git_->say("That isn't a name git can use");
            return false;
        }
        return true;
    }

    const git::Remote* RepositoryController::remoteNamed(const std::string& name) const
    {
        const std::vector<git::Remote>& remotes = model_->info().remotes;
        const auto it = std::find_if(remotes.begin(), remotes.end(), [&name](const git::Remote& remote) { return remote.name == name; });
        return it != remotes.end() ? &*it : nullptr;
    }

    void RepositoryController::add(Kind kind)
    {
        switch (kind)
        {
        case Kind::Branch:
            context_->commands->run("git.createBranch");
            break;
        case Kind::Remote:
            context_->commands->run("git.addRemote");
            break;
        case Kind::Stash:
            context_->commands->run("git.stash");
            break;
        case Kind::Tag:
            context_->commands->run("git.createTag");
            break;
        case Kind::Worktree:
            context_->commands->run("git.addWorktree");
            break;
        case Kind::Setting:
        case Kind::Command:
            break;
        }
    }

    void RepositoryController::open(const RepositoryRow& row)
    {
        switch (row.kind)
        {
        case Kind::Branch:
            if (!row.current)
            {
                branches_->switchToBranch(row.id, row.remote);
            }
            break;
        case Kind::Stash:
            showStash(row);
            break;
        case Kind::Worktree:
            openWorktree(row.id, true);
            break;
        case Kind::Setting:
            row.id == RepositoryModel::kTrust ? static_cast<void>(context_->commands->run(GitController::kTrustCommand)) : changeIdentity();
            break;
        case Kind::Command:
            deleteMerged();
            break;
        case Kind::Remote:
        case Kind::Tag:
            break;   // nothing that is meant by it: the menu has it all
        }
    }

    void RepositoryController::showMenu(const RepositoryRow& row, const newui::Point& at)
    {
        if (row.kind == Kind::Command)
        {
            return;
        }
        auto* menu = createOwned<newui::MenuItem>();
        for (MenuEntry& entry : menuOf(row))
        {
            auto* item = new newui::MenuItem(entry.label);
            menu->addChild(item);
            item->setSeparator(entry.label.empty());
            item->state().setEnabled(entry.run != nullptr);
            if (entry.run)
            {
                item->onClick.add([this, run = std::move(entry.run)](newui::MenuItem&) {
                    newui::RunLoop::current().post(this, run);   // after the menu has closed
                    return newui::SyncReturn::Handled;
                });
            }
        }
        newui::ContextMenu popup;
        popup.show(context_->frame->rootView().windowHandle(), *menu, static_cast<int>(at.x), static_cast<int>(at.y));
        menu->free();
    }

    std::vector<RepositoryController::MenuEntry> RepositoryController::menuOf(const RepositoryRow& row)
    {
        const MenuEntry line;
        switch (row.kind)
        {
        case Kind::Branch:
            return branchMenu(row);
        case Kind::Remote:
            return remoteMenu(row);
        case Kind::Stash:
            return { { "&Apply", [this, row]() { applyStash(row, false); } },
                     { "Apply and &Drop", [this, row]() { applyStash(row, true); } },
                     { "&Show Changes...", [this, row]() { showStash(row); } },
                     { "&Branch From This...", [this, row]() {
                          std::string name;
                          if (settled("Go on") && askName("Create Branch", "A new branch where the stash was made, with its changes, named:", name))
                          {
                              withStash(row.id, [this, name](const std::string& stash) { run("Create " + name, { "stash", "branch", name, stash }); });
                          }
                      } },
                     line,
                     { "D&rop...", [this, row]() {
                          if (confirm("Drop the stash \"" + row.text + "\"?\n\nThe changes in it are lost.", "Drop Stash"))
                          {
                              withStash(row.id, [this](const std::string& stash) { run("Drop stash", { "stash", "drop", stash }); });
                          }
                      } } };
        case Kind::Tag:
            return { { "&Switch to " + row.text + "...", [this, row]() {
                          if (confirm("Switch to the commit of " + row.text + "?\n\nYou won't be on a branch: create one there to keep what you commit.", "Switch to Tag") &&
                              settled("Switch"))
                          {
                              run("Switch to " + row.text, { "switch", "--detach", "refs/tags/" + row.id });
                          }
                      } },
                     { "&Branch From This...", [this, row]() { branches_->createFrom("refs/tags/" + row.id, row.text); } },
                     { "&Compare With " + git_->model().branchText() + "...", [this, row]() { compareWithCurrent("refs/tags/" + row.id); } },
                     line,
                     { "&Push Tag", [this, row]() { pushTag(row.id); } },
                     line,
                     { "&Delete...", [this, row]() {
                          if (confirm("Delete the tag " + row.text + "?\n\nOne on a remote stays there.", "Delete Tag"))
                          {
                              run("Delete " + row.text, { "tag", "-d", "--", row.id });
                          }
                      } } };
        case Kind::Worktree:
            return { { "&Open Folder in a New Window", [this, row]() { openWorktree(row.id, true); } },
                     { "&Show in File Explorer", [this, row]() { openWorktree(row.id, false); } },
                     line,
                     { "&Remove...", [this, row]() {
                          if (confirm("Remove the worktree and its folder?\n\n" + row.id + "\n\nIts branch stays. git refuses if anything in it isn't committed.", "Remove Worktree"))
                          {
                              run("Remove worktree", { "worktree", "remove", "--", row.id });
                          }
                      } } };
        case Kind::Setting:
            if (row.id == RepositoryModel::kTrust)
            {
                return { { git_->client() != nullptr && git_->client()->trusted() ? "&Stop Trusting This Folder's Git Settings" : "&Trust This Folder's Git Settings",
                           [this]() { context_->commands->run(GitController::kTrustCommand); } } };
            }
            return { { "&Change for This Repository...", [this]() { changeIdentity(); } },
                     { "&Use My Global Name and Email", model_->info().ownName || model_->info().ownEmail ? std::function<void()>([this]() { useGlobalIdentity(); }) : nullptr } };
        }
        return {};
    }

    std::vector<RepositoryController::MenuEntry> RepositoryController::branchMenu(const RepositoryRow& row)
    {
        const MenuEntry line;
        const std::string here = git_->model().branchText();
        if (row.current)
        {
            std::vector<MenuEntry> entries = { { "Show in &History", [this, row]() { history_->show(row.id); } },
                                               line,
                                               { "Pu&ll", [this]() { context_->commands->run("git.pull"); } },
                                               { "&Push", [this]() { context_->commands->run("git.push"); } },
                                               line,
                                               { "&Rename...", [this, row]() { renameBranch(row.id); } },
                                               { "&Delete (you are on it)", nullptr } };
            if (model_->info().merging)
            {
                entries.insert(entries.begin(), { { "&Give Up the Merge...", [this]() { giveUpMerge(); } }, line });
            }
            return entries;
        }
        std::vector<MenuEntry> entries = { { "Show in &History", [this, row]() { history_->show(row.id); } },
                                           line,
                                           { row.remote ? "&Switch to a Local Copy" : "&Switch to " + row.text, [this, row]() { branches_->switchToBranch(row.id, row.remote); } },
                                           { "&Merge Into " + here + "...", [this, row]() { merge(row.id); } },
                                           line };
        if (!row.remote)
        {
            const std::vector<git::Branch>& all = model_->info().branches;
            const auto branch = std::find_if(all.begin(), all.end(), [&row](const git::Branch& one) { return !one.remote && one.name == row.id; });
            if (branch != all.end())
            {
                entries.push_back({ branch->upstream.empty() ? "&Push and Set Upstream..." : "&Push", [this, one = *branch]() { pushBranch(one); } });
            }
            entries.push_back({ "&Rename...", [this, row]() { renameBranch(row.id); } });
        }
        entries.push_back({ "&Compare With " + here + "...", [this, row]() { compareWithCurrent(row.id); } });
        if (!row.remote)
        {
            entries.push_back(line);
            entries.push_back({ "&Delete...", [this, row]() { branches_->remove(row.id); } });
        }
        return entries;
    }

    std::vector<RepositoryController::MenuEntry> RepositoryController::remoteMenu(const RepositoryRow& row)
    {
        const git::Remote* found = remoteNamed(row.id);
        if (found == nullptr)
        {
            return {};
        }
        const git::Remote remote = *found;
        const std::string page = git::webAddress(remote.url);
        std::vector<MenuEntry> entries = { { "&Fetch", [this, remote]() { run("Fetch", { "fetch", "--", remote.name }); } },
                                           { "&Copy Address", [this, remote]() {
                                                newui::ClipboardManager::setText(newui::utf8ToUtf16(remote.url), panel_);
                                                git_->say("Copied " + remote.url);
                                            } },
                                           { "Change &Address...", [this, remote]() { changeAddress(remote); } } };
        if (!git::hostOf(remote.url).empty())
        {
            entries.push_back({ git::isSsh(remote.url) ? "&SSH Key..." : "Use &SSH...", [this, remote]() { sshKeys_->open(remote.name, remote.url); } });
        }
        if (!page.empty())
        {
            entries.push_back({});
            entries.push_back({ "&Open in Browser", [page]() { ::ShellExecuteW(nullptr, L"open", newui::utf8ToWide(page).c_str(), nullptr, nullptr, SW_SHOWNORMAL); } });
        }
        entries.push_back({});
        entries.push_back({ "&Remove...", [this, remote]() {
            if (confirm("Remove the remote " + remote.name + " (" + remote.url + ")?\n\nWhat was fetched from it goes from the list. Nothing on the server changes.", "Remove Remote"))
            {
                run("Remove " + remote.name, { "remote", "remove", "--", remote.name });
            }
        } });
        return entries;
    }

    void RepositoryController::merge(const std::string& branch)
    {
        const std::string here = git_->model().branchText();
        if (!confirm("Merge " + branch + " into " + here + "?", "Merge") || !settled("Merge"))
        {
            return;
        }
        git_->act({ "Merge " + branch, { { { "merge", "--no-edit", "--", branch } } } }, [this, branch](bool ok, const std::string& message) {
            if (ok)
            {
                return;
            }
            // Stopped at conflicts, or never begun: git said why, in Output and the status bar.
            git_->read<bool>(this, [](git::Client& client) { return client.stateFiles({ "MERGE_HEAD" }).front().has_value(); }, [this, branch, message](bool merging) {
                if (!merging)
                {
                    return;
                }
                if (confirm("The merge of " + branch + " stopped at conflicts:\n\n" + message.substr(0, 600) +
                                "\n\nTo finish it, settle those files, stage them and commit: No shows them. Give the merge up instead?", "Merge"))
                {
                    run("Give up the merge", { "merge", "--abort" });
                    return;
                }
                context_->commands->run("view.changes");
            });
        });
    }

    void RepositoryController::giveUpMerge()
    {
        if (confirm("Give up the merge?\n\nThe files go back to how they were before it. What you did to fix conflicts is lost.", "Merge"))
        {
            run("Give up the merge", { "merge", "--abort" });
        }
    }

    void RepositoryController::deleteMerged()
    {
        const std::vector<std::string> branches = model_->mergedBranches();
        if (branches.empty())
        {
            return;
        }
        const std::string& main = model_->info().main;
        std::string names;
        for (std::size_t i = 0; i < branches.size() && i < kNamesShown; ++i)
        {
            names += "\n" + branches[i];
        }
        if (branches.size() > kNamesShown)
        {
            names += "\nand " + std::to_string(branches.size() - kNamesShown) + " more";
        }
        if (!confirm((branches.size() == 1 ? "Delete this branch?" : "Delete these " + std::to_string(branches.size()) + " branches?") + "\n" + names + "\n\n" + main +
                         " has all their commits. Branches on remotes stay.", "Delete Merged Branches"))
        {
            return;
        }
        // Moved since they were listed, or not in what is checked out: git refuses those.
        std::vector<std::string> args = { "branch", "-d", "--" };
        args.insert(args.end(), branches.begin(), branches.end());
        run("Delete merged branches", std::move(args));
    }

    void RepositoryController::renameBranch(const std::string& branch)
    {
        std::string name = branch;
        if (askName("Rename Branch", "A new name for " + branch + ":", name) && name != branch)
        {
            run("Rename " + branch, { "branch", "-m", "--", branch, name });
        }
    }

    void RepositoryController::pushBranch(const git::Branch& branch)
    {
        const std::vector<git::Remote>& remotes = model_->info().remotes;
        if (remotes.empty())
        {
            git_->say("The repository has no remote to push to: add one first");
            return;
        }
        if (!branch.upstream.empty())
        {
            // "origin/feature/x": the remote is the one whose name it starts with.
            for (const git::Remote& remote : remotes)
            {
                if (branch.upstream.rfind(remote.name + "/", 0) == 0)
                {
                    run("Push " + branch.name, { "push", "--", remote.name, "refs/heads/" + branch.name + ":refs/heads/" + branch.upstream.substr(remote.name.size() + 1) });
                    return;
                }
            }
            git_->say(branch.name + " follows " + branch.upstream + ", which isn't on a remote");
            return;
        }
        const std::string remote = remoteNamed("origin") != nullptr ? "origin" : remotes.front().name;
        if (confirm("Push the branch " + branch.name + " to " + remote + " for the first time?\n\nIt will follow " + remote + "/" + branch.name + " from now on.", "Push"))
        {
            run("Push " + branch.name, { "push", "--set-upstream", "--", remote, branch.name });
        }
    }

    void RepositoryController::compared(const std::string& title, const git::Comparison& comparison)
    {
        if (!comparison.ok || comparison.files.empty())
        {
            git_->say(comparison.ok ? "There are no differences" : "git can't compare them");
            return;
        }
        picker_.set(title, comparison.files);
        quickPick_->open(picker_);
    }

    void RepositoryController::compareWithCurrent(const std::string& branch)
    {
        const std::string name = branch.rfind("refs/tags/", 0) == 0 ? branch.substr(10) : branch;
        git_->read<git::Comparison>(this, [branch](git::Client& client) { return git::compareBranches(client, "HEAD", branch); },
                                    [this, title = "Changed in " + name + " since it left " + git_->model().branchText()](git::Comparison comparison) { compared(title, comparison); });
    }

    void RepositoryController::showStash(const RepositoryRow& row)
    {
        git_->read<git::Comparison>(this, [commit = row.id](git::Client& client) { return git::compareStash(client, commit); },
                                    [this, title = "Stashed: " + row.text](git::Comparison comparison) { compared(title, comparison); });
    }

    void RepositoryController::addRemote()
    {
        std::string name = remoteNamed("origin") == nullptr ? "origin" : "";
        std::string address;
        if (askName("Add Remote", "A name for the remote:", name) && askName("Add Remote", "The address of " + name + ", from the site's page for the repository:", address))
        {
            run("Add " + name, { "remote", "add", "--", name, address });
        }
    }

    void RepositoryController::changeAddress(const git::Remote& remote)
    {
        std::string address = remote.url;
        if (askName("Change Address", "The address of " + remote.name + ":", address) && address != remote.url)
        {
            run("Change " + remote.name, { "remote", "set-url", "--", remote.name, address });
        }
    }

    void RepositoryController::stash()
    {
        if (git_->model().changedCount() == 0)
        {
            git_->say("There are no changes to stash");
            return;
        }
        std::u16string text;
        if (!settled("Stash") || !newui::TextInputDialog::ask(context_->frame, "Stash Changes", "Puts the changes aside, new files too. What they are (optional):", text))
        {
            return;
        }
        std::vector<std::string> args = { "stash", "push", "--include-untracked" };
        const std::string message = trimmed(newui::utf16ToUtf8(text));
        if (!message.empty())
        {
            args.insert(args.end(), { "-m", message });
        }
        run("Stash", std::move(args));
    }

    void RepositoryController::withStash(const std::string& commit, std::function<void(const std::string& name)> then)
    {
        git_->read<std::string>(this, [commit](git::Client& client) {
            const git::RepositoryInfo now = git::readRepository(client);
            for (std::size_t i = 0; i < now.stashes.size(); ++i)
            {
                if (now.stashes[i].commit == commit)
                {
                    return "stash@{" + std::to_string(i) + "}";
                }
            }
            return std::string();
        }, [this, then = std::move(then)](std::string name) {
            if (name.empty())
            {
                git_->say("That stash isn't there any more");
                return;
            }
            then(name);
        });
    }

    void RepositoryController::applyStash(const RepositoryRow& row, bool drop)
    {
        if (!settled("Apply the stash"))
        {
            return;
        }
        withStash(row.id, [this, drop](const std::string& stash) { run(drop ? "Apply and drop stash" : "Apply stash", { "stash", drop ? "pop" : "apply", stash }); });
    }

    void RepositoryController::createTag()
    {
        std::string name;
        if (askName("Create Tag", "A tag on the last commit of " + git_->model().branchText() + ", named:", name))
        {
            run("Create " + name, { "tag", "--", name });
        }
    }

    void RepositoryController::pushTag(const std::string& tag)
    {
        const std::vector<git::Remote>& remotes = model_->info().remotes;
        if (remotes.empty())
        {
            git_->say("The repository has no remote to push to: add one first");
            return;
        }
        const std::string remote = remoteNamed("origin") != nullptr ? "origin" : remotes.front().name;
        if (confirm("Push the tag " + tag + " to " + remote + "?", "Push Tag"))
        {
            run("Push " + tag, { "push", "--", remote, "refs/tags/" + tag });
        }
    }

    void RepositoryController::addWorktree()
    {
        std::string branch;
        if (!askName("Add Worktree", "Another folder with its own branch checked out. The branch, new or not:", branch))
        {
            return;
        }
        if (git_->client() == nullptr)
        {
            return;   // closed meanwhile
        }
        const fs::path root = git_->client()->isThere() ? fs::u8path(git_->client()->repository().there.root) : git_->model().root();
        std::string part = branch;
        std::replace_if(part.begin(), part.end(), [](char c) { return std::string("/\\:*?\"<>|").find(c) != std::string::npos; }, '-');
        const std::string folder = (root.parent_path() / (root.filename().u8string() + "-" + part)).generic_u8string();
        git_->read<bool>(this, [branch](git::Client& client) { return client.query({ "show-ref", "--verify", "-q", "refs/heads/" + branch }).ok(); },
                         [this, branch, folder](bool exists) {
            if (!confirm((exists ? "Check out " + branch : "Create the branch " + branch + ", checked out") + " in this folder?\n\n" + folder, "Add Worktree"))
            {
                return;
            }
            std::vector<std::string> args = { "worktree", "add" };
            if (exists)
            {
                args.insert(args.end(), { "--", folder, branch });
            }
            else
            {
                args.insert(args.end(), { "-b", branch, "--", folder });
            }
            run("Add worktree", std::move(args));
        });
    }

    void RepositoryController::openWorktree(const std::string& folder, bool inIde)
    {
        if (const std::string host = git_->hostName(); !host.empty())
        {
            git_->say("The worktree is on " + host + ": File > Open Folder on Host... opens it");
            return;
        }
        // The folder is what the repository says it is.
        const paths::CheckedPath path = paths::CheckedPath::check(newui::utf8ToWide(folder));
        std::error_code ec;
        if (!path.isLocal() || !fs::is_directory(fs::path(path.str()), ec))
        {
            git_->say(path.isLocal() ? "The worktree's folder isn't there: Remove takes it from the list" : "The worktree's folder isn't on this computer");
            return;
        }
        const std::wstring target = fs::path(path.str()).make_preferred().wstring();
        if (!inIde)
        {
            ::ShellExecuteW(nullptr, L"explore", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        wchar_t program[32768];
        const DWORD length = ::GetModuleFileNameW(nullptr, program, static_cast<DWORD>(std::size(program)));
        if (length > 0 && length < std::size(program))
        {
            ::ShellExecuteW(nullptr, L"open", program, (L"\"" + target + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        }
    }

    void RepositoryController::changeIdentity()
    {
        const git::RepositoryInfo& info = model_->info();
        std::string who = info.userName.empty() ? std::string() : info.userName + " <" + info.userEmail + ">";
        if (!askName("Commits As", "Who commits in this repository, as: Name <email>", who))
        {
            return;
        }
        const std::size_t open = who.rfind('<');
        const std::size_t close = who.rfind('>');
        const std::string name = trimmed(who.substr(0, open));
        const std::string email = open != std::string::npos && close != std::string::npos && close > open ? trimmed(who.substr(open + 1, close - open - 1)) : std::string();
        if (name.empty() || email.empty() || email[0] == '-')
        {
            git_->say("Write it as: Name <email>");
            return;
        }
        git_->act({ "Commits as " + name, { { { "config", "--local", "user.name", name } }, { { "config", "--local", "user.email", email } } } });
    }

    void RepositoryController::useGlobalIdentity()
    {
        GitAction action;
        action.name = "Use the global name and email";
        for (const auto& [own, key] : { std::pair<bool, const char*>{ model_->info().ownName, "user.name" }, { model_->info().ownEmail, "user.email" } })
        {
            if (own)
            {
                action.steps.push_back({ { "config", "--local", "--unset-all", key } });
            }
        }
        if (!action.steps.empty())
        {
            git_->act(std::move(action));
        }
    }
}
