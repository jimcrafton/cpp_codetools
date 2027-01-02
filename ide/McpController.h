#pragma once

#include "IdeContext.h"
#include "terminal/CommandMatch.h"

#include <cpptools/classapi.h>
#include <dbg/service.h>
#include <mcp/pipe.h>
#include <mcp/policy.h>
#include <mcp/server.h>

#include <newui/controllers.h>

#include <atomic>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace newui
{
    class Button;
    class Label;
    class LabelStyle;
    class RunLoop;
    class View;
}

namespace CodeToolsVsix
{
    class NativeEditor;
    class DesignerEditor;
    struct FileChange;
}

namespace codetools
{
    class BuildController;
    class DebuggerController;
    class ExplorerController;
    class CommandQuestion;

    // The IDE as an MCP server (docs/ide-plan.md, I-M): the tools a client such as Claude Code uses to drive this window. Requests
    // come in on the pipe's threads. The IDE tools run on the UI thread, one at a time, so they see what the user sees, and every
    // edit goes through the editor and its undo history. The debug_* tools (dbg::DebugService) run on the pipe thread against the
    // IDE's own session, which is thread-safe: a call that waits for the next stop does not hold the window, and the debug panel
    // and gutter follow what they do.
    class McpController : public newui::Controller, private mcp::ToolProvider
    {
    public:
        static constexpr int kCallTimeoutMs = 120000;   // a modal dialog holds the UI thread until it closes
        static constexpr std::size_t kDefaultOutputChars = 20000;
        static constexpr std::size_t kMaxDesignerChangedLines = 60;   // per designer_* answer's changed-lines preview
        // class_* (CL-5)
        static constexpr long long kDefaultClassFindLimit = 50;
        static constexpr long long kClassEditWaitSeconds = 30;      // class_edit waits this long for the edit's checks
        static constexpr long long kMaxClassEditWaitSeconds = 120;
        static constexpr int kClassEditPollMs = 100;
        static constexpr long long kSymbolWaitSeconds = 120;       // a search over a large project
        static constexpr int kSymbolPollMs = 30;
        static constexpr std::size_t kSymbolsListed = 50;   // by workspace_symbols, unless it says how many

        static constexpr int kDefaultBuildWaitSeconds = 600;
        // run_script
        static constexpr long long kDefaultScriptWaitSeconds = 60;
        static constexpr long long kMaxScriptWaitSeconds = 600;
        static constexpr std::size_t kMaxScriptArgsChars = 200;   // the question shows them all
        static constexpr std::uintmax_t kMaxScriptBytes = 1u << 20;
        static constexpr long long kCommandWaitSeconds = 60;      // terminal_run
        static constexpr long long kProfileWaitSeconds = 120;     // profile_start: a build, the program, and making the profile
        static constexpr long long kMaxCommandSeconds = 86400;    // timeoutSeconds
        static constexpr std::size_t kMaxCommandChars = 1500;     // as shown to the user, who sees all of it
        static constexpr std::size_t kMaxCommandRows = 10;
        static constexpr std::size_t kMaxNamedFiles = 4;           // buttons in codetools.newui, mcpRequestFile0 on
        static constexpr std::size_t kMaxNamedFileChars = 40;
        static constexpr float kRequestRowHeight = 34.0f;   // codetools.newui, mcpRequestFiles
        static constexpr float kRequestLineHeight = 18.0f;
        // new_project's list of files on the bar, and a dry run's text of a new file
        static constexpr std::size_t kMaxDetailLines = 6;
        static constexpr std::size_t kMaxDetailLineChars = 110;
        static constexpr std::size_t kMaxPlannedTextChars = 8000;
        // How long a tool waits for the user's answer on the request bar before it counts as Deny.
        static constexpr int kConfirmSeconds = 60;

        McpController(ExplorerController& explorer, DebuggerController& debugger, BuildController& build);
        ~McpController() override;

        // Finds the request bar (codetools.newui "mcpRequestBar") and wires its buttons.
        void bind(IdeContext& context);
        // Starts serving (on the UI thread) on `pipeName`, or this user's default name when empty. False, with a note in Output,
        // when another codetools already serves it. The policy level follows Settings::kMcpPolicy from here on.
        bool start(const std::wstring& pipeName = {});
        // Stops serving; pending calls are answered with an error. Before the views go.
        void shutdown();

        const std::wstring& pipeName() const { return pipeName_; }
        int clientCount() const { return pipe_ ? pipe_->clientCount() : 0; }
        mcp::PolicyLevel policy() const { return policy_.load(); }

        // Told every finished tool call, on the pipe thread that served it: who called, the tool, its arguments and the
        // reply (compact JSON), and whether the reply is an error. Must not block.
        using CallObserver = std::function<void(const mcp::ClientProcess& caller, const std::string& tool,
                                                const std::string& argsJson, const std::string& replyJson, bool failed)>;
        void setCallObserver(CallObserver observer);

        // Told when the question bar asks about a call (`question`) and when it goes (empty), with the asking client's
        // pid (0 when unknown). UI thread.
        using AskObserver = std::function<void(unsigned long pid, const std::string& question)>;
        void setAskObserver(AskObserver observer) { askObserver_ = std::move(observer); }

        // Folders open_folder may open, and files outside the open folder the tools may change, without asking ("Always
        // allow"); kept in the session. UI thread.
        const std::vector<std::string>& approvedFolders() const { return approvedFolders_; }
        void setApprovedFolders(std::vector<std::string> folders) { approvedFolders_ = std::move(folders); }
        const std::vector<std::string>& approvedFiles() const { return approvedFiles_; }
        void setApprovedFiles(std::vector<std::string> files) { approvedFiles_ = std::move(files); }
        // Dumps outside the launch roots debug_open_dump may open; kept apart from the files, so opening is not changing.
        const std::vector<std::string>& approvedDumps() const { return approvedDumps_; }
        void setApprovedDumps(std::vector<std::string> dumps) { approvedDumps_ = std::move(dumps); }
        const std::vector<std::string>& approvedReads() const { return approvedReads_; }
        void setApprovedReads(std::vector<std::string> files) { approvedReads_ = std::move(files); }
        // Commands terminal_run may run in the open folder without asking. Changed here by "Always allow" and by the user's
        // Remove in Options; onApprovedCommandsChanged says so.
        const std::vector<AllowedCommand>& approvedCommands() const { return approvedCommands_; }
        void setApprovedCommands(std::vector<AllowedCommand> commands) { approvedCommands_ = std::move(commands); }
        void removeApprovedCommand(const AllowedCommand& command);
        newui::Delegate<McpController> onApprovedCommandsChanged;
        // The process that asked for the last terminal_run command (0: none, or unknown). UI thread.
        unsigned long commandCaller() const { return commandCaller_; }
        // Clients whose file reads were already asked about by their own host (the Claude panel's sidecar): the bar
        // does not ask them again. UI thread.
        void setAskedElsewhere(std::function<bool(unsigned long pid)> asked) { askedElsewhere_ = std::move(asked); }
        // A client's tool changed or created a file (edit_document, cmake_* edits, new_file, ...). UI thread. Empty clears.
        using EditObserver = std::function<void(unsigned long pid, const CodeToolsVsix::FileChange& change)>;
        void setEditObserver(EditObserver observer) { editObserver_ = std::move(observer); }

    protected:
        void beforeDestruction() override;

    private:
        // mcp::ToolProvider, called on a pipe thread.
        std::vector<mcp::ToolInfo> tools() override;
        mcp::JsonReply call(const std::string& name, const json5::value& args) override;
        mcp::JsonReply callTool(const std::string& name, const json5::value& args);   // call() before the observer
        std::vector<mcp::ResourceInfo> resources() override;
        std::optional<std::string> readResource(const std::string& uri) override;
        mcp::JsonReply callDebug(const std::string& name, const json5::value& args);
        // build_* and list_problems: the session is thread-safe, so they run here; starting a run hops to the UI thread
        // (it saves the documents and shows the panel), and waiting for its end happens back on the pipe thread.
        mcp::JsonReply callBuild(const std::string& name, const json5::value& args);
        // Runs a tool on the UI thread and waits for its reply.
        mcp::JsonReply runOnUi(const std::string& name, const json5::value& args);
        // debug_launch may start programs under the open folder only.
        void updateLaunchRoots();
        // Settings::kMcpPolicy -> policy_ (and the debugger tools'). An unknown value means read-only.
        void applyPolicy();

        // Tools that may need the user's answer (docs/ide-mcp-security.md §2, McpPolicy::asksFirst). Below the full policy
        // they wait for Allow / Always allow / Deny on the request bar when check() says so. callGuarded waits on the pipe
        // thread; the rest is on the UI thread.
        enum class Answer
        {
            Allow,
            AlwaysAllow,
            Deny,
            TimedOut,
            Closing
        };
        enum class Ask
        {
            Folder,    // open_folder
            File,      // a file change outside the open folder
            Attach,    // debug_attach: every time
            Dump,      // debug_open_dump outside the launch roots
            Launch,    // debug_launch with a symbol path that is not local (see PermissionRequest::symbols)
            Discard,   // close_document dropping edits that did not come from MCP
            Read,      // read_document/open_document/debug_source of a file outside the open folder
            Script,    // run_script: every time, at every policy
            Question,  // add_target: its plan's own question (a download), at every policy
            Project,   // new_project: every time, at every policy
            Commit,    // git_commit: every time, at every policy
            Command    // terminal_run: at every policy, unless always allowed
        };
        enum class Verdict
        {
            Run,
            AskUser,
            Refuse
        };
        // What the UI thread decided: the tool's reply as JSON text, or (runHere) allowed, a debug_* tool the pipe thread
        // runs itself because it blocks until the debugger stops.
        struct Permit
        {
            std::string json;
            bool runHere = false;
            unsigned long long created = 0;   // debug_attach: the allowed process's creation time
        };
        using PermitPromise = std::shared_ptr<std::promise<Permit>>;
        // A file the script could import, as it was when the user was asked.
        struct ScriptModule
        {
            scripting::ScriptFile file;
            std::optional<std::wstring> unsaved;   // the editor's text, when that has edits (the saved text is what runs)
            bool named = false;                    // on the request bar: unsaved, or changed by an MCP client
        };
        struct PermissionRequest
        {
            Ask kind = Ask::File;
            std::string path;   // the folder, file, dump or exe; for Attach the target, "image (pid N)"
            std::string tool;
            std::string argsText;
            std::string caller;   // callerName() of the asking client
            PermitPromise reply;
            std::string symbols;   // the parts of a debug tool's symbolPath that are not local (paths::SymbolPath::remoteParts)
            unsigned long long created = 0;   // Attach: the target's creation time, checked again just before attaching
            bool outside = false;   // Dump: outside the launch roots (and not yet approved)
            unsigned long pid = 0;   // the asking client
            std::string script;       // Script: the text the user is asked about, which is what runs
            std::string scriptArgs;   // its arguments, as JSON
            std::vector<ScriptModule> modules;   // Script
            std::string question;   // Question: the plan's; Project: what it would make
            std::vector<std::string> details;   // Question, Project: the bar's second row, a line each
            std::vector<std::string> files;   // Commit: what goes into it
            std::string projectPlan;   // Project: every file and its text; what is made must still be this
            scripting::TerminalPlan plan;        // Command
        };
        mcp::JsonReply callGuarded(const std::string& name, const json5::value& args);
        void guard(const std::string& name, const std::string& argsText, const std::string& who, unsigned long pid, PermitPromise reply);
        // Fills request.kind and path; Refuse puts the reason in `error`.
        Verdict check(PermissionRequest& request, const json5::value& args, std::string& error);
        void answer(Answer answer);
        // Runs the tool once it may (a folder: opened here, with how it was approved; a debug_* tool: "", see reply).
        Permit runPermitted(const PermissionRequest& request, const char* approval);
        // The document's unsaved edits all came from edit_document (its text is what the last MCP edit left, and that
        // edit started from a saved or MCP-only state).
        bool editedOnlyByMcp(const std::string& path, const std::wstring& text) const;
        // The file `name` would change; empty when there is none to check (the tool then reports its own error).
        std::string fileToChange(const std::string& name, const json5::value& args);
        bool folderApproved(const std::string& path) const;

        // Who is calling (docs/ide-mcp-security.md §5). callerName: on a pipe thread, the calling client's short name.
        // Each posted call sets currentCaller_ before it runs; showStatus puts it in the status bar. UI thread.
        static std::string callerName();
        void showStatus(const std::string& text);
        void clientChanged(const mcp::ClientProcess& client, bool connected);
        bool fileApproved(const std::string& path) const;
        bool readApproved(const std::string& path) const;   // under the folder, approved to read, or approved to change

        // The tools themselves, on the UI thread. Documents, commands, problems and output go through IdeContext::hosts, as
        // Python's do; what only MCP has (the policy, the questions, whose edits they were) stays here.
        // inToolCall_ is set while it runs: an edit made then is the calling client's (currentPid_).
        mcp::JsonReply run(const std::string& name, const json5::value& args);
        mcp::JsonReply runTool(const std::string& name, const json5::value& args);
        mcp::JsonReply status();
        mcp::JsonReply openFolder(const json5::value& args);
        mcp::JsonReply listDocuments();
        mcp::JsonReply openDocument(const json5::value& args);
        mcp::JsonReply readDocument(const json5::value& args);
        mcp::JsonReply editDocument(const json5::value& args);
        // UI thread: reads the text and keeps the work under "formatId"; finishFormat() has it done, on the client's thread.
        mcp::JsonReply startFormat(const json5::value& args);
        mcp::JsonReply finishFormat(const json5::value& args, mcp::JsonReply started);
        std::map<unsigned long long, scripting::DocumentFormat> formats_;   // UI thread
        unsigned long long lastFormat_ = 0;
        mcp::JsonReply saveDocument(const json5::value& args);
        mcp::JsonReply closeDocument(const json5::value& args);
        mcp::JsonReply listCommands();
        mcp::JsonReply runCommand(const json5::value& args);
        mcp::JsonReply readOutput(const json5::value& args);
        mcp::JsonReply startBuild(const std::string& name, const json5::value& args);
        mcp::JsonReply selectPreset(const json5::value& args);
        // cmake_* (McpCMakeTools.cpp): the selected preset's File API model, and edits through CMakeEditService.
        mcp::JsonReply cmakeTarget(const json5::value& args);
        mcp::JsonReply cmakeEdit(const std::string& name, const json5::value& args);
        // designer_* (McpDesignerTools.cpp, C-6): the design in a Designer tab, changed through its own undoable steps.
        mcp::JsonReply designerState(const json5::value& args);
        // Pipe thread: designer_state's answer plus the controller's base classes and their methods (the index, else a
        // libclang parse of the header, which takes seconds: never on the UI thread).
        mcp::JsonReply withControllerApi(mcp::JsonReply state);
        // Runs `work` on the UI thread and waits; false when the IDE is closing or did not answer in time.
        bool waitOnUi(const std::function<void()>& work);
        mcp::JsonReply designerClasses(const json5::value& args);
        mcp::JsonReply designerEdit(const json5::value& args);
        mcp::JsonReply designerWire(const json5::value& args);
        mcp::JsonReply designerCreateController(const json5::value& args);
        // class_* and diagram_edit (McpClassTools.cpp, CL-5). classRead and classEdit and diagramEdit run on the UI thread;
        // callClassEdit, on the pipe thread, applies through classEdit and then waits for the edit's checks.
        mcp::JsonReply classRead(const std::string& name, const json5::value& args);
        mcp::JsonReply classEdit(const json5::value& args);
        mcp::JsonReply callClassEdit(const json5::value& args);
        // Waits for the checks of the edit in `applied` (its editId): the answer is its `texts` and `lists`, and what they found.
        mcp::JsonReply withEditChecks(const json5::value& args, const mcp::JsonReply& applied, const std::vector<const char*>& texts,
                                      const std::vector<const char*>& lists);
        // find_references, rename_symbol, workspace_symbols and search_files (McpSymbolTools.cpp): started on the UI thread, finished from the pipe's.
        mcp::JsonReply startSymbols(const std::string& name, const json5::value& args);
        // git_* (McpSymbolTools.cpp): started and waited for as the searches are.
        mcp::JsonReply startGit(const std::string& name, const json5::value& args);
        mcp::JsonReply startProfileQuery(const std::string& name, const json5::value& args);   // profile_list and profile_report, as those
        void checkCommit(PermissionRequest& request, const json5::value& args);
        // profile_start and profile_stop. The first two run on the UI thread; the last, on the pipe's, waits for the end of recording `id`
        // (0: the one that is made now).
        mcp::JsonReply startProfile(const json5::value& args);
        mcp::JsonReply stopProfile();
        mcp::JsonReply profileResult(unsigned long long id, long long waitSeconds);
        mcp::JsonReply finishSymbols(const std::string& name, const json5::value& args, mcp::JsonReply started);
        mcp::JsonReply renameAnswer(unsigned long long id);
        mcp::JsonReply diagramEdit(const json5::value& args);
        // run_script and script_* (McpScriptTools.cpp). checkScript and scriptText throw HostError; checkScript fills the
        // request and shows the file. startScript runs what the user allowed. scriptResult is for the pipe thread.
        void checkScript(PermissionRequest& request, const json5::value& args);
        std::string scriptText(const std::string& path) const;
        std::vector<ScriptModule> importable(const std::string& script) const;
        // The open documents with unsaved edits: pathKey -> text.
        std::map<std::string, std::wstring> unsavedTexts() const;
        // The request bar's second row: the named modules, each a button that opens the file. Returns the same in words, all
        // of them, or nothing when there are none.
        std::string nameModules(const PermissionRequest& request);
        void openNamed(std::size_t index);
        bool mcpScriptCalls() const;   // the IDE is doing something a run_script script asked for
        static std::vector<std::string> scriptArguments(const json5::value& args);
        mcp::JsonReply startScript(const PermissionRequest& request);
        mcp::JsonReply scriptResult(long long waitSeconds, long long maxChars);
        mcp::JsonReply cancelScript();
        // new_file, add_target, new_project and project_templates (McpCreateTools.cpp), through IdeContext::hosts.create. The
        // checks throw HostError. new_file and add_target write under the open folder only, at every policy.
        Verdict checkAddTarget(PermissionRequest& request, const json5::value& args);
        void checkNewProject(PermissionRequest& request, const json5::value& args);
        std::string underFolder(const std::string& tool, const std::string& path) const;   // made absolute
        void checkWrites(const std::string& tool, const scripting::CreateResult& plan) const;
        scripting::NewTargetSpec targetSpec(const json5::value& args) const;
        mcp::JsonReply newFile(const json5::value& args);
        mcp::JsonReply addTarget(const json5::value& args);
        mcp::JsonReply newProject(const json5::value& args);
        mcp::JsonReply projectTemplates();
        // The request bar's second row: request.details. Returns them in words.
        std::string showDetails(const PermissionRequest& request);
        newui::LabelStyle& detailsStyle();
        static std::size_t tailStart(const std::string& text, long long maxChars);   // of its last maxChars bytes, or just after
        // terminal_* (McpTerminalTools.cpp). checkCommand throws HostError. showCommand puts the command and what to know about it
        // under the question; false when it can't be shown whole. commandResult is for the pipe thread.
        Verdict checkCommand(PermissionRequest& request, const json5::value& args);
        bool commandApproved(const scripting::TerminalPlan& plan) const;
        void approveCommand(const scripting::TerminalPlan& plan);
        bool showCommand(const PermissionRequest& request);
        void fitCommand();
        mcp::JsonReply startCommand(const PermissionRequest& request);
        mcp::JsonReply commandResult(long long waitSeconds, long long maxChars);
        mcp::JsonReply cancelCommand();
        // The file a designer_* edit would change that is not approved yet, else the .newui; empty when unknown.
        std::string designerFileToChange(const std::string& name, const json5::value& args);
        // Records an MCP edit of path (for close_document's question) and tells the edit observer.
        void noteMcpEdit(const CodeToolsVsix::FileChange& change, bool onlyMcpBefore);
        void noteMcpEdit(const scripting::FileEdit& edit);   // of one that changed nothing: not
        // The CMake file a cmake_* edit would change (planned, not applied); empty when it would change none.
        std::string cmakeEditFile(const std::string& name, const json5::value& args);

        std::size_t tabIndexOf(const std::string& path) const;

        IdeContext* context_ = nullptr;
        ExplorerController& explorer_;
        DebuggerController& debugger_;
        BuildController& build_;
        newui::RunLoop* loop_ = nullptr;   // the UI thread's
        std::wstring pipeName_;
        std::unique_ptr<dbg::DebugService> debugTools_;
        std::unique_ptr<mcp::Server> server_;
        std::unique_ptr<mcp::PipeServer> pipe_;
        std::atomic<bool> closing_{false};
        // Parsed controller APIs, by header path + text + flags: the parse takes seconds.
        static constexpr std::size_t kMaxControllerApis = 16;
        std::mutex controllerApiMutex_;
        std::map<std::string, std::vector<cpptools::ClassApi>> controllerApis_;
        std::atomic<mcp::PolicyLevel> policy_{mcp::PolicyLevel::Standard};
        std::vector<mcp::ClientProcess> clients_;   // connected now
        std::mutex observerMutex_;
        CallObserver callObserver_;
        AskObserver askObserver_;
        struct McpEdit
        {
            std::size_t textHash = 0;   // the document's text after the last MCP edit
            bool onlyMcp = false;
        };
        std::map<std::string, McpEdit> mcpEdits_;   // by pathKey
        std::set<std::string> mcpTouched_;          // files an MCP client edited or saved since codetools started, by pathKey
        newui::View* alwaysAllowButton_ = nullptr;
        std::string currentCaller_;
        unsigned long long scriptRun_ = 0;   // the last script run_script started (UI thread)
        unsigned long currentPid_ = 0;   // the process of the call running now (0: unknown)
        bool inToolCall_ = false;        // a tool is running (run())
        const PermissionRequest* allowed_ = nullptr;   // what the running tool was allowed as (runPermitted)
        EditObserver editObserver_;
        std::vector<std::string> approvedFolders_;
        std::vector<std::string> approvedFiles_;   // "Always allow"
        std::vector<std::string> allowedFiles_;    // "Allow": until codetools closes
        std::vector<std::string> approvedDumps_;
        std::vector<std::string> approvedReads_;   // "Always allow"
        std::vector<std::string> allowedReads_;    // "Allow": until codetools closes
        std::function<bool(unsigned long pid)> askedElsewhere_;
        std::vector<std::string> allowedDumps_;
        std::vector<AllowedCommand> approvedCommands_;
        unsigned long long commandRun_ = 0;   // the last command terminal_run started (UI thread)
        unsigned long commandCaller_ = 0;
        std::unique_ptr<PermissionRequest> pending_;   // the one request on the bar, if any
        newui::View* requestBar_ = nullptr;
        newui::Label* requestText_ = nullptr;
        newui::View* requestFiles_ = nullptr;          // the second row
        newui::Label* requestFilesText_ = nullptr;
        std::vector<newui::Button*> requestFileButtons_;
        newui::Label* requestFilesMore_ = nullptr;
        CommandQuestion* requestCommand_ = nullptr;    // in a row of its own, mcpRequestCommand
    };
}
