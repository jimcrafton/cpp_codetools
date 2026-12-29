#include "DesignerCommandsController.h"

#include "CommandsController.h"
#include "DocumentsController.h"

#include <DesignerEditor.h>
#include <DesignerSurface.h>
#include <DesignerView.h>
#include <DocumentTabs.h>
#include <Workspace.h>

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

using namespace CodeToolsVsix;

namespace codetools
{
    namespace
    {
        std::vector<DesignerSurfaceInfo> builtSurfaces()
        {
            std::vector<DesignerSurfaceInfo> built;
            for (const DesignerSurfaceInfo& surface : designerSurfaces())
            {
                if (surface.available)
                {
                    built.push_back(surface);
                }
            }
            return built;
        }
    }

    DesignerView* DesignerCommandsController::designer() const
    {
        const auto* editor = dynamic_cast<const DesignerEditor*>(context_->documents->tabs().activeEditor());
        DesignerView* view = editor != nullptr ? editor->designer() : nullptr;
        return view != nullptr && view->workspace() != nullptr ? view : nullptr;
    }

    void DesignerCommandsController::add(const std::string& id, const std::string& name, const std::string& icon,
                                         std::function<void(View&)> run, std::function<bool(View&)> can,
                                         std::function<bool(View&)> checked, Access access, const std::string& canvasKey)
    {
        Command command{ id, [this, run = std::move(run)]() {
            if (DesignerView* view = designer())
            {
                run(*view);
            }
        }, [this, can = std::move(can)]() {
            DesignerView* view = designer();
            return view != nullptr && can(*view);
        } };
        command.icon = icon.empty() ? icon : "Images/icons/toolbar/" + icon + ".svg";
        if (checked)
        {
            command.checked = [this, checked = std::move(checked)]() {
                DesignerView* view = designer();
                return view != nullptr && checked(*view);
            };
        }
        command.safeForMcp = access == Access::ViewOnly;
        if (!canvasKey.empty())
        {
            command.tooltip = [tip = name + " (" + canvasKey + ")"]() { return tip; };
        }
        context_->commands->add(std::move(command));
        context_->commands->setLabel(id, "Designer: " + name);
    }

    void DesignerCommandsController::bind(IdeContext& context)
    {
        context_ = &context;
        const auto shown = [](View& view) { return view.workspace()->surface() == DesignerSurface::Designer; };
        // Leaving Source applies its text; with an error in it, the Source page stays and says so.
        add("designer.design", "Design", "", [](View& view) { view.setSourceMode(false); }, shown,
            [](View& view) { return !view.isSourceMode(); });
        add("designer.source", "Source", "", [](View& view) { view.setSourceMode(true); }, shown,
            [](View& view) { return view.isSourceMode(); }, Access::ViewOnly);
        add("designer.toolbox", "Toolbox", "toolbox", [](View& view) { view.workspace()->showToolbox(!view.workspace()->toolboxShown()); },
            shown, [](View& view) { return view.workspace()->toolboxShown(); }, Access::ViewOnly);
        add("designer.properties", "Outline and Properties", "properties",
            [](View& view) { view.workspace()->showProperties(!view.workspace()->propertiesShown()); }, shown,
            [](View& view) { return view.workspace()->propertiesShown(); }, Access::ViewOnly);

        const auto atLeast = [](std::size_t count) { return [count](View& view) { return view.canArrange(count); }; };
        const auto align = [&](const char* id, const char* name, const char* icon, AlignKind kind) {
            add(id, name, icon, [kind](View& view) { view.alignSelection(kind); }, atLeast(2));
        };
        align("designer.alignLeft", "Align Left", "align-left", AlignKind::Left);
        align("designer.alignCenter", "Align Center", "align-center", AlignKind::HorizontalCenter);
        align("designer.alignRight", "Align Right", "align-right", AlignKind::Right);
        align("designer.alignTop", "Align Top", "align-top", AlignKind::Top);
        align("designer.alignMiddle", "Align Middle", "align-middle", AlignKind::VerticalMiddle);
        align("designer.alignBottom", "Align Bottom", "align-bottom", AlignKind::Bottom);
        add("designer.spaceHorizontally", "Space Evenly Horizontally", "distribute-horizontally",
            [](View& view) { view.distributeSelection(DistributeKind::Horizontal); }, atLeast(3));
        add("designer.spaceVertically", "Space Evenly Vertically", "distribute-vertically",
            [](View& view) { view.distributeSelection(DistributeKind::Vertical); }, atLeast(3));
        const auto same = [&](const char* id, const char* name, const char* icon, MatchSizeKind kind) {
            add(id, name, icon, [kind](View& view) { view.matchSizeSelection(kind); }, atLeast(2));
        };
        same("designer.sameWidth", "Make Same Width", "same-width", MatchSizeKind::Width);
        same("designer.sameHeight", "Make Same Height", "same-height", MatchSizeKind::Height);
        same("designer.sameSize", "Make Same Size", "same-size", MatchSizeKind::Both);
        // Their keys are the canvas's own (DesignerView::handleKeyDown).
        const auto order = [&](const char* id, const char* name, const char* icon, ZOrderOp op, const char* key) {
            add(id, name, icon, [op](View& view) { view.reorderSelection(op); }, [](View& view) { return view.canReorder(); },
                {}, Access::Changes, key);
        };
        order("designer.bringToFront", "Bring to Front", "bring-to-front", ZOrderOp::BringToFront, "Ctrl+Shift+PgUp");
        order("designer.bringForward", "Bring Forward", "bring-forward", ZOrderOp::BringForward, "Ctrl+PgUp");
        order("designer.sendBackward", "Send Backward", "send-backward", ZOrderOp::SendBackward, "Ctrl+PgDn");
        order("designer.sendToBack", "Send to Back", "send-to-back", ZOrderOp::SendToBack, "Ctrl+Shift+PgDn");

        add("designer.createController", "Create Controller", "create-controller", [](View& view) { view.ensureController(); },
            [](View& view) { return view.canCreateController(); });
        add("designer.askClaude", "Ask Claude About the Selection", "ask-claude",
            [](View& view) { view.onAskClaude(view, view.selectionText()); }, [](View& view) { return view.hasSelection(); });
    }

    ToolbarSpec DesignerCommandsController::toolbar()
    {
        ToolbarDropDown surfaces;
        surfaces.name = "designerSurface";
        surfaces.tooltip = "What the Designer shows";
        surfaces.width = kSurfaceWidth;
        surfaces.rows = []() {
            std::vector<std::string> names;
            for (const DesignerSurfaceInfo& surface : builtSurfaces())
            {
                names.push_back(surface.name);
            }
            return names;
        };
        surfaces.selected = [this]() {
            const std::vector<DesignerSurfaceInfo> built = builtSurfaces();
            const DesignerView* view = designer();
            for (std::size_t i = 0; view != nullptr && i < built.size(); ++i)
            {
                if (built[i].id == view->workspace()->surface())
                {
                    return std::optional<std::size_t>(i);
                }
            }
            return std::optional<std::size_t>();
        };
        surfaces.pick = [this](std::size_t row) {
            const std::vector<DesignerSurfaceInfo> built = builtSurfaces();
            DesignerView* view = designer();
            if (view != nullptr && row < built.size())
            {
                view->workspace()->showSurface(built[row].id);
            }
        };
        ToolbarSpec spec;
        spec.id = "designer";
        spec.title = "Designer";
        spec.shown = [this]() { return designer() != nullptr; };
        const auto run = &ToolbarItem::run;
        spec.items = { ToolbarItem::list(std::move(surfaces)), run("designer.design"), run("designer.source"), ToolbarItem::separator(),
                       run("designer.toolbox"), run("designer.properties"), ToolbarItem::separator(),
                       run("designer.alignLeft"), run("designer.alignCenter"), run("designer.alignRight"),
                       run("designer.alignTop"), run("designer.alignMiddle"), run("designer.alignBottom"), ToolbarItem::separator(),
                       run("designer.spaceHorizontally"), run("designer.spaceVertically"), ToolbarItem::separator(),
                       run("designer.sameWidth"), run("designer.sameHeight"), run("designer.sameSize"), ToolbarItem::separator(),
                       run("designer.bringToFront"), run("designer.bringForward"), run("designer.sendBackward"),
                       run("designer.sendToBack"), ToolbarItem::separator(),
                       run("designer.createController"), run("designer.askClaude") };
        return spec;
    }
}
