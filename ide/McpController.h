#pragma once

#include "IdeContext.h"

#include <dbg/service.h>
#include <mcp/pipe.h>
#include <mcp/server.h>

#include <newui/controllers.h>

#include <atomic>
#include <memory>
#include <string>

namespace newui
{
    class RunLoop;
}

namespace CodeToolsVsix
{
    class NativeEditor;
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

        McpController(ExplorerController& explorer, OutputController& output, DebuggerController& debugger, BuildController& build);
        ~McpController() override;

        void bind(IdeContext& context);
        // Starts serving (on the UI thread). False, with a note in Output, when another codetools already serves this user.
        bool start();
        // Stops serving; pending calls are answered with an error. Before the views go.
        void shutdown();

        const std::wstring& pipeName() const { return pipeName_; }
        int clientCount() const { return pipe_ ? pipe_->clientCount() : 0; }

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
    };
}
