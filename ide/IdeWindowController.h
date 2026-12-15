#pragma once

#include "IdeContext.h"
#include "Session.h"

#include <newui/controllers.h>

#include <filesystem>
#include <string>

namespace newui
{
    class StatusPane;
}

namespace codetools
{
    class BuildController;
    class CommandsController;
    class DebuggerController;
    class DocumentsController;
    class ExplorerController;
    class McpController;
    class OutputController;

    // What the command line asked for.
    struct IdeOptions
    {
        std::string folder;
        std::string debugExe;
        bool mcp = true;   // serve MCP (--no-mcp turns it off)
    };

    // The composition root: loads nothing itself (codetools.newui is loaded into the frame first), builds the feature controllers
    // when the window exists, wires them through an IdeContext and keeps the session. Owned by the frame.
    class IdeWindowController : public newui::FrameController
    {
    public:
        IdeWindowController(newui::Frame& frame, IdeOptions options, std::filesystem::path sessionPath);

        // Applies the saved window position (before the window is made).
        void applySavedBounds();

    protected:
        void frameDidLoad() override;
        void frameWillClose() override;

    private:
        void addViewCommands();
        void bindMenus();
        void setStatus(const std::string& text);
        void setFolderText(const std::string& folder);
        void saveSession();

        IdeOptions options_;
        std::filesystem::path sessionPath_;
        Session session_;
        IdeContext context_;
        ExplorerController* explorer_ = nullptr;
        OutputController* output_ = nullptr;
        DebuggerController* debugger_ = nullptr;
        BuildController* build_ = nullptr;
        McpController* mcp_ = nullptr;
        newui::StatusPane* statusMessage_ = nullptr;
        newui::StatusPane* statusDebug_ = nullptr;
        newui::StatusPane* statusFolder_ = nullptr;
    };
}
