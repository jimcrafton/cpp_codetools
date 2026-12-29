#pragma once

#include "../IdeContext.h"

#include <git/client.h>

#include <newui/controllers.h>
#include <newui/dialogs.h>

#include <memory>
#include <optional>
#include <string>

namespace mcp
{
    class PipeServer;
}

namespace newui
{
    class TextField;
}

namespace codetools
{
    // git's or ssh's question, and a field for the answer: dots, unless it is a user name or a yes. The chrome is
    // Resources/gitprompt.newui. Modal, on the stack.
    // @ui role=dialog: a modal dialog on the stack that wires the controls its .newui loaded
    class GitPromptDialog : public newui::Dialog
    {
    public:
        explicit GitPromptDialog(const std::string& prompt);
        std::string answer() const;
        // Only what is known not to be a secret is shown as it is typed.
        static bool isSecret(const std::string& prompt);

    private:
        newui::TextField* field_ = nullptr;   // in the dialog's tree
    };

    // Answers GIT_ASKPASS and SSH_ASKPASS for one git command at a time: a pipe with a name nobody can guess, that only
    // codetools_askpass.exe started by that git may use (its job), and a dialog. What is typed goes to git and nowhere else: not
    // to Output, not to MCP or Claude. Base: newui::Controller. Owner: GitController (createOwned).
    class GitCredentials : public newui::Controller
    {
    public:
        GitCredentials();
        ~GitCredentials() override;

        void bind(IdeContext& context);
        // For the next command: the variables, and the hooks that tell which process it is. Questions show over `parent`, an open
        // modal dialog, else the window.
        git::ActOptions options(newui::Frame* parent = nullptr);
        // Before the user is asked. Handled: `answer` is what to say, or nothing to refuse.
        newui::Delegate<GitCredentials, const std::string& /*prompt*/, std::optional<std::string>& /*answer*/> onAsked;
        // Ends the command that runs.
        void stopCommand();
        // It ended: the pipe goes.
        void finished();
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        struct Shared;
        // On a pipe thread: nothing when it isn't git's, or the user cancelled.
        static std::optional<std::string> ask(const std::shared_ptr<Shared>& shared, const std::string& prompt);

        IdeContext* context_ = nullptr;
        std::shared_ptr<Shared> shared_;
        std::unique_ptr<mcp::PipeServer> server_;
    };
}
