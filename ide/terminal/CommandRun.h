#pragma once

#include "FolderWatch.h"
#include "PtySession.h"

#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <cstddef>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace codetools
{
    class DocumentsController;
    class TerminalModel;

    // The command MCP's terminal_run runs in the Claude tab, one at a time: from its start to the files it changed, whose open
    // documents are reloaded. It ends when its shell does; what that left running is stopped then.
    // Base: newui::Controller. Owner: TerminalController (createOwned).
    class CommandRun : public newui::Controller
    {
    public:
        struct Request
        {
            std::string command;
            std::string profile;
            PtyOptions options;                                 // cwd: the open folder
            std::vector<std::filesystem::path> skippedFolders;  // whose files are not reported
            std::size_t timeoutSeconds = 0;                     // 0: none
        };

        explicit CommandRun(DocumentsController& documents);

        // Starts it in `model`, whose end is told with modelEnded(). Throws scripting::HostError when it can't.
        unsigned long long start(TerminalModel& model, const Request& request);
        void cancel() { stop("cancelled"); }
        void modelEnded(TerminalModel& model, int exitCode);   // of any model: another's is ignored
        bool runsIn(const TerminalModel& model) const { return model_ == &model; }

        const scripting::TerminalRun& run() const { return run_; }   // id 0: none yet
        std::string output(bool& cut) const;

        // It is over: what it changed.
        newui::Delegate<CommandRun, const FolderChanges&> onFinished;

    protected:
        void beforeDestruction() override;

    private:
        void stop(const std::string& why);
        void finish(FolderChanges changes);
        static std::string textOf(const TerminalModel& model, bool& cut);

        DocumentsController& documents_;
        TerminalModel* model_ = nullptr;   // while the shell runs; it tells before it goes (modelEnded)
        scripting::TerminalRun run_;
        std::string output_;               // once the shell has ended
        bool cut_ = false;
        std::map<std::string, std::filesystem::file_time_type> savedHere_;   // the IDE's own saves: not the command's changes
        FolderWatch watch_;
    };
}
