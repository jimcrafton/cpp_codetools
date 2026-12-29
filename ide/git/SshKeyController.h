#pragma once

#include "../IdeContext.h"
#include "../WorkerThread.h"

#include <git/sshkeys.h>

#include <newui/controllers.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace codetools
{
    class GitController;
    class GitCredentials;
    class SshKeyDialog;

    // Git > SSH Keys and a remote's "Use SSH...": runs SshKeyDialog, and ssh-keygen and ssh for it. The user's alone: not for MCP or
    // scripts. A passphrase goes to ssh-keygen through GitCredentials, never on a command line. Base: newui::Controller. Owner: the
    // root view (createOwned).
    class SshKeyController : public newui::Controller
    {
    public:
        SshKeyController();
        ~SshKeyController() override;

        void bind(IdeContext& context, GitController& git);
        // For that remote of the repository; empty: just keys.
        void open(const std::string& remote, const std::string& url);
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        void make(const git::NewKey& key, const std::string& passphrase);
        void tryKey(const std::string& host, const std::filesystem::path& key, const std::string& fingerprint);
        // From the worker: on the window's thread, while the dialog shows.
        void answer(std::function<void()> show);
        // What ssh-keygen or ssh asks, when the user need not be.
        bool answered(const std::string& prompt, std::optional<std::string>& answer);
        // The repository uses the key from now on.
        void use(const std::string& remote, const std::string& sshUrl, const std::filesystem::path& key, bool named);

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
        newui::RunLoop* loop_ = nullptr;
        GitCredentials* credentials_ = nullptr;   // owned (createOwned)
        SshKeyDialog* dialog_ = nullptr;          // while it shows
        std::uint64_t run_ = 0;                   // an answer to an earlier dialog is dropped
        git::SshTools tools_;
        std::filesystem::path folder_;
        bool making_ = false;                     // ssh-keygen runs, else ssh
        std::string passphrase_;                  // the new key's, while it is made
        std::string agreed_;                      // the server's fingerprint, as the user agreed to it
        std::string seen_;                        // as the server showed it
        WorkerThread worker_;
    };
}
