#pragma once

#include "../IdeContext.h"

#include <newui/controllers.h>

#include <filesystem>
#include <string>
#include <vector>

namespace newui
{
    class MenuItem;
}

namespace codetools
{
    class BuildController;
    class DebuggerController;
    class ExplorerController;
    class PythonConsolePanel;
    class ScriptConsoleModel;

    // Python scripting in the IDE (docs/feature-roadmap.md, feature 37): the Python Console panel and the interpreter behind
    // it, the Scripts menu, and what happens in the IDE passed on to the scripts' handlers (codetools.on). Only the user runs
    // Python: a script MCP asks for (McpController, run_script) runs once the user has allowed that very run.
    class ScriptingController : public newui::Controller, public scripting::ScriptHost
    {
    public:
        static constexpr std::size_t kMaxMenuScripts = 40;
        static constexpr const char* kScriptsFolder = "scripts";   // in the folder's .codetools

        // Adds the panel, view.pythonConsole and script.runActive. Before the docks are built.
        void bind(IdeContext& context, ExplorerController& explorer, BuildController& build, DebuggerController& debugger);
        // Tools > Scripts: filled each time it shows.
        void bindScriptsMenu(newui::MenuItem& item);
        // Stops the script and Python (the window is closing).
        void shutdown();

        bool scriptRunning() override;
        unsigned long long startScript(const std::string& path, const std::string& source, const std::vector<std::string>& arguments) override;
        std::optional<scripting::ScriptRun> scriptRun(unsigned long long id) override;
        void cancelScript(unsigned long long id) override;

    protected:
        void beforeDestruction() override;

    private:
        void show();
        void watchEvents(BuildController& build, DebuggerController& debugger);
        void fillScriptsMenu(newui::MenuItem& item);
        // The .py files of the folder's .codetools\scripts, by name; those starting with "_" are for the others to import.
        std::vector<std::filesystem::path> projectScripts() const;
        std::string activeScript() const;   // the selected tab's .py file, else empty
        // The user's: saves the file if it is open with edits, runs it and shows the console. The status bar says why not.
        void runFile(const std::string& path);

        IdeContext* context_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        ScriptConsoleModel* model_ = nullptr;     // owned (createOwned)
        PythonConsolePanel* panel_ = nullptr;     // owned by the dock panel's view tree; null once that is gone
    };
}
