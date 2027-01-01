#include "SshKeyController.h"

#include "../CommandsController.h"
#include "GitActOptions.h"
#include "GitController.h"
#include "GitModel.h"
#include "SshKeyDialog.h"

#include <git/repository.h>

#include <newui/frame.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <windows.h>

#include <vector>

namespace codetools
{
    namespace fs = std::filesystem;

    SshKeyController::SshKeyController() = default;
    SshKeyController::~SshKeyController() = default;

    void SshKeyController::bind(IdeContext& context, GitController& git)
    {
        context_ = &context;
        git_ = &git;
        loop_ = &newui::RunLoop::current();
        askpass_ = createOwned<Askpass>();
        askpass_->bind(context, "ssh");
        connect(askpass_->onAsked, [this](Askpass&, const std::string& prompt, std::optional<std::string>& answer) {
            return answered(prompt, answer) ? newui::SyncReturn::Handled : newui::SyncReturn::Ignored;
        });
        context.commands->add(userOnly({ "git.sshKeys", [this]() {
            if (git_->client() == nullptr)
            {
                open("", "");
                return;
            }
            git_->read<git::RepositoryInfo>(this, [](git::Client& client) { return git::readRepository(client); }, [this](git::RepositoryInfo info) {
                const git::Remote* chosen = nullptr;
                for (const git::Remote& remote : info.remotes)
                {
                    if (chosen == nullptr || remote.name == "origin")
                    {
                        chosen = &remote;
                    }
                }
                open(chosen != nullptr ? chosen->name : "", chosen != nullptr ? chosen->url : "");
            });
        } }));
    }

    void SshKeyController::shutdown()
    {
        if (context_ == nullptr)
        {
            return;
        }
        ++run_;
        askpass_->stopCommand();
        askpass_->shutdown();
        worker_.stop();
        loop_->cancelPosts(this);
    }

    void SshKeyController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void SshKeyController::open(const std::string& remote, const std::string& url)
    {
        if (dialog_ != nullptr)
        {
            return;
        }
        if (const std::string host = git_->hostName(); !host.empty())
        {
            git_->say("git uses the SSH keys on " + host + " for this folder: make one there, in a terminal");
            return;
        }
        const build::Environment env = build::currentEnvironment();
        tools_ = git::findSshTools(git::findGit(env, git_->model().root()));
        folder_ = git::sshFolder(env);
        if (!tools_.found() || folder_.empty())
        {
            git_->say("ssh wasn't found: it comes with Git for Windows");
            return;
        }
        SshKeyDialog::Setup setup;
        setup.folder = folder_;
        const std::string host = git::hostOf(url);
        if (!host.empty())   // a folder's needs no key
        {
            setup.remote = remote;
            setup.url = url;
            setup.sshUrl = git::sshAddress(url);
            setup.host = host;
        }
        wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1] = L"";
        DWORD length = MAX_COMPUTERNAME_LENGTH + 1;
        if (::GetComputerNameW(computer, &length))
        {
            setup.computer = newui::wideToUtf8(computer);
        }
        const std::string sshUrl = setup.sshUrl;
        SshKeyDialog dialog(std::move(setup));
        connect(dialog.onMake, [this](SshKeyDialog&, const git::NewKey& key, const std::string& passphrase) {
            make(key, passphrase);
            return newui::SyncReturn::Handled;
        });
        connect(dialog.onTry, [this](SshKeyDialog&, const std::string& to, const fs::path& key, const std::string& fingerprint) {
            tryKey(to, key, fingerprint);
            return newui::SyncReturn::Handled;
        });
        dialog_ = &dialog;
        const std::uint64_t run = ++run_;
        worker_.add([this, run, tools = tools_, folder = folder_]() {
            std::vector<git::SshKey> keys = git::listKeys(tools, folder);
            answer([this, run, keys = std::move(keys)]() {
                if (run == run_ && dialog_ != nullptr)
                {
                    dialog_->setKeys(keys);
                }
            });
        });
        const bool chosen = dialog.showModal(context_->frame) == newui::DialogResult::Ok && dialog.choice().has_value();
        dialog_ = nullptr;
        ++run_;
        askpass_->stopCommand();
        askpass_->finished();
        passphrase_.clear();
        if (chosen)
        {
            use(remote, dialog.choice()->toSsh ? sshUrl : std::string(), dialog.choice()->key, dialog.choice()->named);
        }
    }

    void SshKeyController::answer(std::function<void()> show)
    {
        // Not post(): a dialog's own message loop leaves those until it closes.
        loop_->postIdle(this, [show = std::move(show)]() {
            show();
            return true;
        });
    }

    bool SshKeyController::answered(const std::string& prompt, std::optional<std::string>& answer)
    {
        if (making_)
        {
            // Only for the new key's passphrase; anything else ssh-keygen may ask (to replace a file) is refused.
            if (prompt.find("passphrase") != std::string::npos)
            {
                answer = passphrase_;
            }
            return true;
        }
        const std::string shown = git::fingerprintAsked(prompt);
        if (shown.empty())
        {
            return prompt.find("(yes/no") != std::string::npos;   // a yes to something else: refused. A passphrase: the user's
        }
        // The fingerprint is an answer ssh takes: it connects only if the server's is that one.
        seen_ = shown;
        answer = shown == agreed_ ? agreed_ : std::string("no");
        return true;
    }

    void SshKeyController::make(const git::NewKey& key, const std::string& passphrase)
    {
        making_ = true;
        passphrase_ = passphrase;
        const git::ActOptions options = actOptions(askpass_->hooks(dialog_));
        worker_.add([this, run = run_, tools = tools_, folder = folder_, key, options]() {
            const git::Output made = git::makeKey(tools, key, options);
            const std::string problem = made.ok() ? std::string() : made.err.empty() ? std::string("ssh-keygen failed") : made.err;
            std::vector<git::SshKey> keys = made.ok() ? git::listKeys(tools, folder) : std::vector<git::SshKey>();
            answer([this, run, keys = std::move(keys), file = key.file, problem]() {
                if (run == run_ && dialog_ != nullptr)
                {
                    askpass_->finished();
                    passphrase_.clear();
                    dialog_->keyMade(keys, file, problem);
                }
            });
        });
    }

    void SshKeyController::tryKey(const std::string& host, const fs::path& key, const std::string& fingerprint)
    {
        making_ = false;
        agreed_ = fingerprint;
        seen_.clear();
        const git::ActOptions options = actOptions(askpass_->hooks(dialog_));
        worker_.add([this, run = run_, tools = tools_, host, key, options]() {
            const git::Output output = git::tryKey(tools, host, key, options);
            answer([this, run, output]() {
                if (run == run_ && dialog_ != nullptr)
                {
                    askpass_->finished();
                    dialog_->tried(git::resultOfTry(output), seen_);
                }
            });
        });
    }

    void SshKeyController::use(const std::string& remote, const std::string& sshUrl, const fs::path& key, bool named)
    {
        git_->read<bool>(this, [](git::Client& client) { return client.query({ "config", "--local", "--get", "core.sshCommand" }).ok(); },
                         [this, remote, sshUrl, key, named](bool names) {
            GitAction action;
            action.name = "Use SSH for " + remote;
            if (!named || names)
            {
                action.steps.push_back({ { "config", "--local", "core.sshCommand", git::sshCommandFor(key) } });
            }
            if (!sshUrl.empty())
            {
                action.steps.push_back({ { "remote", "set-url", "--", remote, sshUrl } });
            }
            if (!action.steps.empty())
            {
                git_->act(std::move(action));
            }
        });
    }
}
