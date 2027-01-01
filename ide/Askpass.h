#pragma once

#include "IdeContext.h"

#include <build/process.h>

#include <newui/controllers.h>
#include <newui/dialogs.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace mcp
{
    class PipeServer;
}

namespace git
{
    class RunningThere;
}

namespace newui
{
    class TextField;
}

namespace codetools
{
    // git's or ssh's question, and a field for the answer: dots, unless it is a user name or a yes. The chrome is
    // Resources/askprompt.newui. Modal, on the stack.
    // @ui role=dialog: a modal dialog on the stack that wires the controls its .newui loaded
    class AskpassDialog : public newui::Dialog
    {
    public:
        AskpassDialog(const std::string& title, const std::string& prompt);
        std::string answer() const;
        // Only what is known not to be a secret is shown as it is typed.
        static bool isSecret(const std::string& prompt);

    private:
        newui::TextField* field_ = nullptr;   // in the dialog's tree
    };

    // What a command that may ask needs: variables on top of its environment, and calls that tell which process it is.
    struct AskpassHooks
    {
        std::vector<std::pair<std::string, std::string>> env;
        std::function<void(build::Process&)> started;   // it runs until ended; any thread
        std::function<void()> ended;
        // For a command on a host (hostHooks()): what runs there, and its questions; any thread, and ask() waits for the user.
        std::function<void(std::shared_ptr<git::RunningThere>)> startedThere;
        std::function<std::optional<std::string>(const std::string& prompt)> ask;
    };

    // Answers GIT_ASKPASS and SSH_ASKPASS for one git or ssh command at a time: a pipe with a name nobody can guess, that only
    // codetools_askpass.exe started by that command may use (its job), and a dialog. What is typed goes to the command and nowhere
    // else: not to Output, not to MCP or Claude. Base: newui::Controller. Owner: the controller that runs the commands (createOwned).
    class Askpass : public newui::Controller
    {
    public:
        Askpass();
        ~Askpass() override;

        // who: whose questions they are, "git" or "ssh": the dialog's title.
        void bind(IdeContext& context, std::string who);
        // For the next command. Questions show over `parent`, an open modal dialog, else the window.
        AskpassHooks hooks(newui::Frame* parent = nullptr);
        // The same for one that runs on a host, whose questions come over its connection. host: its name, for the dialog's title.
        AskpassHooks hostHooks(const std::string& host);
        // Before the user is asked. Handled: `answer` is what to say, or nothing to refuse.
        newui::Delegate<Askpass, const std::string& /*prompt*/, std::optional<std::string>& /*answer*/> onAsked;
        // Ends the command that runs.
        void stopCommand();
        // It ended: the pipe goes.
        void finished();
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        struct Shared;
        // On a pipe thread: nothing when it isn't the command's, or the user cancelled.
        static std::optional<std::string> ask(const std::shared_ptr<Shared>& shared, const std::string& prompt);
        static std::optional<std::string> question(const std::shared_ptr<Shared>& shared, const std::string& prompt);
        void begin(newui::Frame* parent, const std::string& title);

        IdeContext* context_ = nullptr;
        std::string who_;
        std::shared_ptr<Shared> shared_;
        std::unique_ptr<mcp::PipeServer> server_;
    };
}
