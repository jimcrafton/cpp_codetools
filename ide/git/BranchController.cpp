#include "BranchController.h"

#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../QuickPickModel.h"
#include "GitController.h"
#include "GitModel.h"

#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/runloop.h>
#include <newui/textinputdialog.h>
#include <newui/utils.h>

#include <ctime>

namespace codetools
{
    namespace
    {
        constexpr const char* kCreate = "create:";
        constexpr const char* kLocal = "local:";
        constexpr const char* kRemote = "remote:";

        std::vector<std::string> split(const std::string& text, char end)
        {
            std::vector<std::string> parts;
            for (std::size_t from = 0; from < text.size();)
            {
                std::size_t at = text.find(end, from);
                at = at == std::string::npos ? text.size() : at;
                parts.push_back(text.substr(from, at - from));
                from = at + 1;
            }
            return parts;
        }
    }

    void BranchPicker::start(QuickPickModel& model)
    {
        model.setBusy(true);
        owner_.branches([this, &model, question = ++question_](std::vector<BranchController::Branch> branches) {
            if (question != question_)
            {
                return;
            }
            model.setBusy(false);
            std::vector<QuickPickItem> items;
            if (!deleting_)
            {
                QuickPickItem create;
                create.text = "Create a branch from " + owner_.git_->model().branchText() + "...";
                create.id = kCreate;
                items.push_back(std::move(create));
            }
            for (const BranchController::Branch& branch : branches)
            {
                if (branch.current || (deleting_ && branch.remote))
                {
                    continue;
                }
                QuickPickItem item;
                item.text = branch.name;
                item.detail = branch.detail;
                item.id = (branch.remote ? kRemote : kLocal) + branch.name;
                items.push_back(std::move(item));
            }
            if (items.empty())
            {
                model.setNote("There is no other branch");
            }
            model.add(std::move(items));
        });
    }

    void BranchPicker::picked(const QuickPickItem& item)
    {
        if (deleting_)
        {
            owner_.remove(item.text);
        }
        else
        {
            owner_.pickSwitch(item.id);
        }
    }

    BranchController::BranchController() : switcher_(*this, false), deleter_(*this, true) {}

    void BranchController::bind(IdeContext& context, GitController& git, QuickPickController& quickPick)
    {
        context_ = &context;
        git_ = &git;
        quickPick_ = &quickPick;
        const auto idle = [this]() { return git_->model().ready() && git_->model().action().empty(); };
        const auto add = [this, idle](const char* id, std::function<void()> run) { context_->commands->add(userOnly({ id, std::move(run), idle })); };
        add("git.switchBranch", [this]() { quickPick_->open(switcher_); });
        add("git.createBranch", [this]() { create(); });
        add("git.deleteBranch", [this]() { quickPick_->open(deleter_); });
        add("git.fetch", [this]() { run("Fetch", { "fetch" }); });
        add("git.pull", [this]() { run("Pull", { "pull" }); });
        add("git.push", [this]() { push(); });
        connect(git.onBranchClicked, [this](GitController&) {
            context_->commands->run("git.switchBranch");
            return newui::SyncReturn::Handled;
        });
    }

    void BranchController::shutdown()
    {
        if (context_ != nullptr)
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void BranchController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    bool BranchController::confirm(const std::string& question, const std::string& title) const
    {
        return newui::Dialog::showMessageBox(context_->frame->frameHandle(), question, title, newui::MessageBoxButtons::YesNo,
                                             newui::MessageBoxIcon::Question) == newui::DialogResult::Yes;
    }

    void BranchController::run(const std::string& name, std::vector<std::string> args)
    {
        git_->act({ name, { { std::move(args) } } });
    }

    void BranchController::branches(std::function<void(std::vector<Branch>)> done)
    {
        git_->read<std::vector<Branch>>(this, [](git::Client& client) {
            std::vector<Branch> found;
            const git::Output output = client.query({ "for-each-ref", "--sort=-committerdate",
                                                      "--format=%(refname)%01%(HEAD)%01%(committerdate:unix)%01%(contents:subject)", "refs/heads", "refs/remotes" });
            const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
            for (const bool remote : { false, true })
            {
                const std::string prefix = remote ? "refs/remotes/" : "refs/heads/";
                for (const std::string& line : split(output.ok() ? output.out : std::string(), '\n'))
                {
                    const std::vector<std::string> parts = split(line, '\x01');
                    if (parts.size() < 3 || parts[0].rfind(prefix, 0) != 0)
                    {
                        continue;
                    }
                    Branch branch;
                    branch.name = parts[0].substr(prefix.size());
                    branch.remote = remote;
                    branch.current = parts[1] == "*";
                    branch.detail = (parts.size() > 3 ? parts[3].substr(0, 60) + ", " : std::string()) + git::relativeDate(std::strtoll(parts[2].c_str(), nullptr, 10), now);
                    if (!remote || (branch.name.size() > 5 && branch.name.compare(branch.name.size() - 5, 5, "/HEAD") != 0))
                    {
                        found.push_back(std::move(branch));
                    }
                }
            }
            return found;
        }, std::move(done));
    }

    void BranchController::pickSwitch(const std::string& id)
    {
        if (id == kCreate)
        {
            create();
            return;
        }
        if (id.rfind(kLocal, 0) == 0)
        {
            const std::string name = id.substr(std::string(kLocal).size());
            switchTo(name, { "switch", "--no-guess", name });
            return;
        }
        // The local branch of that name, made to follow it when there is none.
        const std::string remote = id.substr(std::string(kRemote).size());
        const std::string name = remote.substr(remote.find('/') + 1);
        branches([this, remote, name](std::vector<Branch> all) {
            for (const Branch& branch : all)
            {
                if (!branch.remote && branch.name == name)
                {
                    switchTo(name, { "switch", "--no-guess", name });
                    return;
                }
            }
            switchTo(name, { "switch", "--track", remote });
        });
    }

    void BranchController::switchTo(const std::string& branch, std::vector<std::string> args)
    {
        if (context_->documents->unsavedCount() > 0 && !confirm("Some open files have unsaved changes, which stay in their tabs over the other branch's files. "
                                                               "Switch to " + branch + " all the same?", "Switch Branch"))
        {
            return;
        }
        git_->act({ "Switch to " + branch, { { args } } }, [this, branch, args](bool ok, const std::string& message) {
            if (ok || git_->model().changedCount() == 0)
            {
                return;
            }
            if (confirm("git didn't switch to " + branch + ", because of changes that aren't committed:\n\n" + message.substr(0, 800) +
                            "\n\nStash them and switch? They are kept: \"git stash pop\" brings them back.", "Switch Branch"))
            {
                git_->act({ "Stash and switch to " + branch,
                            { { { "stash", "push", "--include-untracked", "-m", "codetools: before switching to " + branch } }, { args } } });
            }
        });
    }

    void BranchController::switchToBranch(const std::string& name, bool remote)
    {
        pickSwitch((remote ? kRemote : kLocal) + name);
    }

    void BranchController::create()
    {
        createFrom("HEAD", git_->model().branchText());
    }

    void BranchController::createFrom(const std::string& start, const std::string& shown)
    {
        std::u16string text;
        if (!newui::TextInputDialog::ask(context_->frame, "Create Branch", "A new branch from " + shown + ", named:", text))
        {
            return;
        }
        std::string name = newui::utf16ToUtf8(text);
        name = name.substr(0, name.find_last_not_of(" \t") + 1);
        if (name.empty() || name[0] == '-')
        {
            git_->say("That isn't a name for a branch");
            return;
        }
        std::vector<std::string> args = { "switch", "-c", name };
        if (start != "HEAD")   // which there is none of before the first commit
        {
            args.insert(args.end(), { "--no-track", start });
        }
        run("Create " + name, std::move(args));
    }

    void BranchController::remove(const std::string& branch)
    {
        if (!confirm("Delete the branch " + branch + "?", "Delete Branch"))
        {
            return;
        }
        git_->act({ "Delete " + branch, { { { "branch", "-d", "--", branch } } } }, [this, branch](bool ok, const std::string& message) {
            if (!ok && confirm("git didn't delete " + branch + ":\n\n" + message.substr(0, 400) +
                                   "\n\nDelete it all the same? Commits that are only on it are lost.", "Delete Branch"))
            {
                run("Delete " + branch, { "branch", "-D", "--", branch });
            }
        });
    }

    void BranchController::push()
    {
        const git::Status& status = git_->model().status();
        if (status.branch.empty() || status.commit.empty())
        {
            git_->say(status.commit.empty() ? "There is no commit to push yet" : "Not on a branch: there is nothing to push it to");
            return;
        }
        if (!status.upstream.empty())
        {
            run("Push", { "push" });
            return;
        }
        git_->read<std::string>(this, [branch = status.branch](git::Client& client) {
            for (const std::string& key : { "branch." + branch + ".pushRemote", std::string("remote.pushDefault"), "branch." + branch + ".remote" })
            {
                const git::Output set = client.query({ "config", "--get", key });
                if (set.ok() && set.out.size() > 1)
                {
                    return split(set.out, '\n').front();
                }
            }
            const git::Output output = client.query({ "remote" });
            const std::vector<std::string> remotes = output.ok() ? split(output.out, '\n') : std::vector<std::string>();
            for (const std::string& remote : remotes)
            {
                if (remote == "origin")
                {
                    return remote;
                }
            }
            return remotes.empty() ? std::string() : remotes.front();
        }, [this](std::string remote) { pushNew(remote); });
    }

    void BranchController::pushNew(const std::string& remote)
    {
        const std::string branch = git_->model().status().branch;
        if (remote.empty())
        {
            git_->say("The repository has no remote to push to (git remote add origin <address>)");
            return;
        }
        if (confirm("Push the branch " + branch + " to " + remote + " for the first time?\n\nIt will follow " + remote + "/" + branch + " from now on.", "Push"))
        {
            run("Push", { "push", "--set-upstream", "--", remote, branch });
        }
    }
}
