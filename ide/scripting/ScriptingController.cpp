#include "ScriptingController.h"

#include "../CommandsController.h"
#include "PythonConsolePanel.h"
#include "ScriptConsoleModel.h"

#include <newui/dockcontroller.h>
#include <newui/layout.h>

namespace codetools
{
    void ScriptingController::bind(IdeContext& context)
    {
        context_ = &context;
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
