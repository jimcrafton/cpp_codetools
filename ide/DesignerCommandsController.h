#pragma once

#include "IdeContext.h"
#include "ToolbarsController.h"

#include <newui/controllers.h>

#include <functional>
#include <string>

namespace CodeToolsVsix
{
    class DesignerView;
}

namespace codetools
{
    // The designer.* commands, on the active tab's Designer, and the Designer toolbar, which shows while there is one.
    // Base: newui::Controller. Owner: the window's root view (createOwned).
    class DesignerCommandsController : public newui::Controller
    {
    public:
        void bind(IdeContext& context);
        // After bind().
        ToolbarSpec toolbar();

    private:
        using View = CodeToolsVsix::DesignerView;
        static constexpr float kSurfaceWidth = 140.0f;

        // ViewOnly: safe for MCP's run_command.
        enum class Access { ViewOnly, Changes };

        // The active tab's; null when that is something else.
        View* designer() const;
        // `run` on the active Designer, while `can` says so. canvasKey: the canvas's own key for it, for the tooltip.
        void add(const std::string& id, const std::string& name, const std::string& icon, std::function<void(View&)> run,
                 std::function<bool(View&)> can, std::function<bool(View&)> checked = {}, Access access = Access::Changes,
                 const std::string& canvasKey = {});

        IdeContext* context_ = nullptr;
    };
}
