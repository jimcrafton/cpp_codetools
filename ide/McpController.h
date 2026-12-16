#pragma once

#include "IdeContext.h"

#include <dbg/service.h>
#include <mcp/pipe.h>
#include <mcp/policy.h>
#include <mcp/server.h>

#include <newui/controllers.h>

#include <atomic>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace newui
{
    class Label;
    class RunLoop;
    class View;
}

namespace CodeToolsVsix
{
    class NativeEditor;
    struct CMakeEditRequest;
}

namespace codetools
{
    class BuildController;
    class DebuggerController;
    class ExplorerController;
    class OutputController;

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

        static constexpr int kDefaultBuildWaitSeconds = 600;
        // How long a tool waits for the user's answer on the request bar before it counts as Deny.
        static constexpr int kConfirmSeconds = 60;

        McpController(ExplorerController& explorer, OutputController& output, DebuggerController& debugger, BuildController& build);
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

        // Folders open_folder may open, and files outside the open folder the tools may change, without asking ("Always
        // allow"); kept in the session. UI thread.
        const std::vector<std::string>& approvedFolders() const { return approvedFolders_; }
        void setApprovedFolders(std::vector<std::string> folders) { approvedFolders_ = std::move(folders); }
        const std::vector<std::string>& approvedFiles() const { return approvedFiles_; }
        void setApprovedFiles(std::vector<std::string> files) { approvedFiles_ = std::move(files); }

    protected:
        void beforeDestruction() override;

    private:
        // mcp::ToolProvider, called on a pipe thread.
        std::vector<mcp::ToolInfo> tools() override;
        mcp::JsonReply call(const std::string& name, const json5::value& args) override;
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
            Discard    // close_document dropping edits that did not come from MCP
        };
        enum class Verdict
        {
            Run,
            AskUser,
            Refuse
        };
        struct PermissionRequest
        {
            Ask kind = Ask::File;
            std::string path;   // the folder, file or dump; for Attach the target, "image (pid N)"
            std::string tool;
            std::string argsText;
            std::string caller;   // callerName() of the asking client
            // The tool's reply as JSON text; empty: allowed, a debug_* tool the pipe thread runs itself (it blocks).
            std::shared_ptr<std::promise<std::string>> reply;
        };
        mcp::JsonReply callGuarded(const std::string& name, const json5::value& args);
        void guard(const std::string& name, const std::string& argsText, const std::string& who,
                   std::shared_ptr<std::promise<std::string>> reply);
        // Fills request.kind and path; Refuse puts the reason in `error`.
        Verdict check(PermissionRequest& request, const json5::value& args, std::string& error);
        void answer(Answer answer);
        // Runs the tool once it may (a folder: opened here, with how it was approved; a debug_* tool: "", see reply).
        std::string runPermitted(const PermissionRequest& request, const char* approval);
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

        // The tools themselves, on the UI thread.
        mcp::JsonReply run(const std::string& name, const json5::value& args);
        mcp::JsonReply status();
        mcp::JsonReply openFolder(const json5::value& args);
        mcp::JsonReply listDocuments();
        mcp::JsonReply openDocument(const json5::value& args);
        mcp::JsonReply readDocument(const json5::value& args);
        mcp::JsonReply editDocument(const json5::value& args);
        mcp::JsonReply saveDocument(const json5::value& args);
        mcp::JsonReply closeDocument(const json5::value& args);
        mcp::JsonReply listCommands();
        mcp::JsonReply runCommand(const json5::value& args);
        mcp::JsonReply readOutput(const json5::value& args);
        mcp::JsonReply startBuild(const std::string& name, const json5::value& args);
        mcp::JsonReply selectPreset(const json5::value& args);
        // cmake_* (McpCMakeTools.cpp): the selected preset's File API model, and edits through CMakeEditService.
        static std::vector<mcp::ToolInfo> cmakeTools();
        mcp::JsonReply cmakeTarget(const json5::value& args);
        mcp::JsonReply cmakeEdit(const std::string& name, const json5::value& args);
        // The CMake file a cmake_* edit would change (planned, not applied); empty when it would change none.
        std::string cmakeEditFile(const std::string& name, const json5::value& args);
        static bool cmakeRequest(const std::string& name, const json5::value& args, CodeToolsVsix::CMakeEditRequest& request,
                                 std::string& error);

        // The open tab showing `path` (an absolute path, any separators), or opens it. Null when it cannot be opened.
        CodeToolsVsix::NativeEditor* editorFor(const std::string& path, std::string& error);
        std::size_t tabIndexOf(const std::string& path) const;

        IdeContext* context_ = nullptr;
        ExplorerController& explorer_;
        OutputController& output_;
        DebuggerController& debugger_;
        BuildController& build_;
        newui::RunLoop* loop_ = nullptr;   // the UI thread's
        std::wstring pipeName_;
        std::unique_ptr<dbg::DebugService> debugTools_;
        std::unique_ptr<mcp::Server> server_;
        std::unique_ptr<mcp::PipeServer> pipe_;
        std::atomic<bool> closing_{false};
        std::atomic<mcp::PolicyLevel> policy_{mcp::PolicyLevel::Standard};
        std::vector<mcp::ClientProcess> clients_;   // connected now
        struct McpEdit
        {
            std::size_t textHash = 0;   // the document's text after the last MCP edit
            bool onlyMcp = false;
        };
        std::map<std::string, McpEdit> mcpEdits_;   // by pathKey
        newui::View* alwaysAllowButton_ = nullptr;
        std::string currentCaller_;
        std::vector<std::string> approvedFolders_;
        std::vector<std::string> approvedFiles_;   // "Always allow"
        std::vector<std::string> allowedFiles_;    // "Allow": until codetools closes
        std::unique_ptr<PermissionRequest> pending_;   // the one request on the bar, if any
        newui::View* requestBar_ = nullptr;
        newui::Label* requestText_ = nullptr;
    };
}
