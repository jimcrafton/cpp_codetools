#include "ScriptingController.h"

#include "../BuildController.h"
#include "../CommandsController.h"
#include "../DebuggerController.h"
#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "../McpPolicy.h"
#include "../StateFile.h"
#include "../Workspace.h"
#include "../hosts/DocumentLookup.h"
#include "PythonConsolePanel.h"
#include "ScriptConsoleModel.h"
#include "ScriptScope.h"

#include <newui/dockcontroller.h>
#include <newui/layout.h>
#include <newui/menus.h>
#include <newui/utils.h>

#include <DocumentTabs.h>
#include <NativeEditor.h>
#include <paths/paths.h>

#include <algorithm>
#include <utility>

namespace codetools
{
    namespace
    {
        bool isPython(const std::filesystem::path& file)
        {
            return newui::toLowerCase(file.extension().u8string()) == ".py";
        }
    }

    void ScriptingController::bind(IdeContext& context, ExplorerController& explorer, BuildController& build, DebuggerController& debugger)
    {
        context_ = &context;
        explorer_ = &explorer;
        scripting::setIdeHosts(context.hosts);
        model_ = createOwned<ScriptConsoleModel>(
            scripting::findPythonHome(scripting::executableDirectory(), std::filesystem::u8path(CPPTOOLS_PYTHON_DEV_HOME)));
        auto* dockPanel = new newui::Panel("pythonConsole", "Python Console", newui::PanelBody::Fill);
        panel_ = new PythonConsolePanel(*model_);
        panel_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        dockPanel->body().addChild(panel_);
        connect(panel_->onFreeing(), [this](newui::Component&) {
            panel_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        newui::PanelSpec spec;
        spec.id = "pythonConsole";
        spec.title = "Python Console";
        spec.side = newui::DockSide::Bottom;
        spec.panel = dockPanel;
        context.docks->add(spec);
        context.commands->add({"view.pythonConsole", [this]() { show(); }});   // not mcpSafe: only the user runs Python
        context.commands->add(userOnly({"script.runActive", [this]() { runFile(activeScript()); },
                                        [this]() { return !scriptRunning() && !activeScript().empty(); }}));
        folder_ = explorer.folder();
        connect(model_->onFinished, [this](ScriptConsoleModel&, const scripting::ScriptResult&) {
            for (const std::string& scripts : std::exchange(leftScripts_, {}))
            {
                model_->removeHandlers([&scripts](const scripting::ScriptHandler& handler) {
                    return !handler.fromMcp && !handler.file.empty() && McpPolicy::isUnder(handler.file, scripts);
                });
            }
            return newui::SyncReturn::Ignored;
        });
        watchEvents(build, debugger);
    }

    void ScriptingController::watchEvents(BuildController& build, DebuggerController& debugger)
    {
        connect(context_->documents->onSaved, [this](DocumentsController&, const std::string& path) {
            // Not what a handler saves itself: it would be called again, for ever.
            if (!(!model_->handling().empty() && scripting::scriptCallRunning()))
            {
                model_->raise({"file_saved", path, std::nullopt, std::nullopt});
            }
            return newui::SyncReturn::Ignored;
        });
        connect(build.onRunFinished, [this](BuildController&, const build::Status&) {
            if (model_->handling() != "build_finished")   // a handler that builds, likewise
            {
                model_->raise({"build_finished", {}, context_->hosts.build->buildState(), std::nullopt});
            }
            return newui::SyncReturn::Ignored;
        });
        connect(debugger.onStopped, [this](DebuggerController&, const scripting::DebugStop& stop) {
            model_->raise({"debugger_stopped", {}, std::nullopt, stop});
            return newui::SyncReturn::Ignored;
        });
        connect(explorer_->onFolderChanged, [this](ExplorerController&, const std::string& folder) {
            folderChanged(folder);   // first: the old folder's scripts do not hear of the new one
            if (!folder.empty())
            {
                model_->raise({"folder_opened", folder, std::nullopt, std::nullopt});
            }
            return newui::SyncReturn::Ignored;
        });
    }

    void ScriptingController::folderChanged(const std::string& folder)
    {
        const std::string old = std::exchange(folder_, folder);
        if (old.empty() || samePath(newui::utf8ToWide(old), newui::utf8ToWide(folder)))
        {
            return;
        }
        const std::string scripts = (std::filesystem::u8path(old) / Workspace::kFolderName / kScriptsFolder).u8string();
        model_->removeHandlers([&scripts](const scripting::ScriptHandler& handler) { return leavesWithFolder(handler, scripts); });
        if (model_->running())
        {
            leftScripts_.push_back(scripts);
        }
    }

    void ScriptingController::bindScriptsMenu(newui::MenuItem& item)
    {
        connect(item.onBeforeShow, [this](newui::MenuItem& menu) {
            fillScriptsMenu(menu);
            return newui::SyncReturn::Handled;
        });
    }

    std::vector<std::filesystem::path> ScriptingController::projectScripts() const
    {
        std::vector<std::filesystem::path> scripts;
        const std::filesystem::path root = std::filesystem::u8path(explorer_->folder());
        const std::filesystem::path folder = root / Workspace::kFolderName / kScriptsFolder;
        // Listing a folder on a network can hang; a link that leads out of the open folder isn't the project's.
        if (explorer_->folder().empty() || !paths::CheckedPath::check(folder.wstring()).isLocal() ||
            !McpPolicy::resolvesUnder(folder.u8string(), root.u8string()))
        {
            return scripts;
        }
        std::error_code ec;
        for (std::filesystem::directory_iterator at(folder, ec), end; !ec && at != end; at.increment(ec))
        {
            std::error_code ignored;
            if (isPython(at->path()) && at->path().filename().u8string()[0] != '_' && at->is_regular_file(ignored))
            {
                scripts.push_back(at->path());
            }
        }
        std::sort(scripts.begin(), scripts.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) {
            return newui::toLowerCase(a.filename().u8string()) < newui::toLowerCase(b.filename().u8string());
        });
        if (scripts.size() > kMaxMenuScripts)
        {
            scripts.resize(kMaxMenuScripts);
        }
        return scripts;
    }

    void ScriptingController::fillScriptsMenu(newui::MenuItem& item)
    {
        item.deleteChildren();
        auto* active = new newui::MenuItem("Run Active File");
        active->state().setEnabled(context_->commands->enabled("script.runActive"));
        active->onClick.add([this](newui::MenuItem&) {
            context_->commands->run("script.runActive");
            return newui::SyncReturn::Handled;
        });
        item.addChild(active);
        item.addChild(newui::MenuItem::Separator());
        const std::vector<std::filesystem::path> scripts = projectScripts();
        for (const std::filesystem::path& script : scripts)
        {
            std::string text;
            for (const char c : script.stem().u8string())
            {
                text += c == '&' ? "&&" : std::string(1, c);
            }
            auto* child = new newui::MenuItem(text);
            child->state().setEnabled(!scriptRunning());
            child->onClick.add([this, path = script.u8string()](newui::MenuItem&) {
                runFile(path);
                return newui::SyncReturn::Handled;
            });
            item.addChild(child);
        }
        if (scripts.empty())
        {
            auto* none = new newui::MenuItem("No Scripts in .codetools\\scripts");
            none->state().setEnabled(false);
            item.addChild(none);
        }
    }

    std::string ScriptingController::activeScript() const
    {
        const std::wstring path = context_->documents->tabs().activePath();
        return isPython(path) ? newui::wideToUtf8(path) : std::string();
    }

    void ScriptingController::runFile(const std::string& path)
    {
        try
        {
            CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
            const std::size_t index = tabIndexOf(tabs, path);
            std::string file = path;
            if (index != static_cast<std::size_t>(-1) && tabs.editorAt(index) != nullptr && tabs.editorAt(index)->isDirty())
            {
                file = context_->hosts.documents->save(path);
            }
            std::string source;
            if (!statefile::read(std::filesystem::u8path(file), source))
            {
                throw scripting::HostError("cannot read " + file);
            }
            scripting::ScriptContext context;
            context.file = file;
            start(std::move(context), source);
            show();
        }
        catch (const scripting::HostError& e)
        {
            context_->status(e.what());
        }
    }

    bool ScriptingController::scriptRunning()
    {
        return model_->running();
    }

    unsigned long long ScriptingController::startScript(const std::string& path, const std::string& source, const std::vector<std::string>& arguments,
                                                        const std::vector<scripting::ScriptFile>& modules)
    {
        scripting::ScriptContext context;
        context.file = path;
        context.arguments = arguments;
        context.fromMcp = true;
        context.modules = modules;
        context.modules.push_back({path, source});   // a module of its own may import it back
        return start(std::move(context), source);
    }

    unsigned long long ScriptingController::start(scripting::ScriptContext context, const std::string& source)
    {
        if (model_->running())
        {
            throw scripting::HostError("a script is already running (Escape in the Python Console stops it)");
        }
        context.file = std::filesystem::u8path(context.file).lexically_normal().make_preferred().u8string();
        const unsigned long long id = model_->runFile(source, context);
        if (id == 0)
        {
            throw scripting::HostError("Python cannot start: the Python Console says why");
        }
        return id;
    }

    std::optional<scripting::ScriptRun> ScriptingController::scriptRun(unsigned long long id)
    {
        return model_->fileRun(id);
    }

    void ScriptingController::cancelScript(unsigned long long id)
    {
        const std::optional<scripting::ScriptRun> run = model_->fileRun(id);
        if (run && run->running)
        {
            model_->cancel();
        }
    }

    void ScriptingController::show()
    {
        context_->docks->showPanel("pythonConsole");
        if (panel_ != nullptr)
        {
            panel_->takeFocus();
        }
    }

    void ScriptingController::shutdown()
    {
        if (model_ != nullptr)
        {
            model_->shutdown();
            scripting::setIdeHosts({});
        }
    }

    void ScriptingController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }
}
