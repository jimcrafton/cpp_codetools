#pragma once

#include <newui/component.h>
#include <newui/subview.h>

#include <functional>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // One designable control type (double-click or drag it onto the design surface - see
    // Toolbox.h) - a display name plus a factory building a fresh,
    // unattached instance the caller addChild()s wherever it wants.
    struct ToolboxEntry
    {
        std::string displayName;
        std::function<newui::SubView*()> factory;

        // Resources/-relative path (e.g. "Images/icons/toolbox/button.svg"),
        // resolved via newui::Bundle::resourcePath() - empty if this entry
        // has no icon yet (Toolbox.cpp falls back to text-only for those,
        // same as before every entry had one).
        std::string iconResourceName;

        // A non-visual entry (a controller or model) instead: factory is empty and this builds it. The
        // Designer gives what it makes to the document's root, which shows it in the component tray.
        std::function<newui::Component*()> componentFactory;

        bool isComponent() const { return static_cast<bool>(componentFactory); }
    };

    struct ToolboxCategory
    {
        std::string displayName;
        std::vector<ToolboxEntry> entries;
    };

    // Static registry of designable control types, grouped by category -
    // matches bluesky/designer-surface/Main.dc.html's own Toolbox listing
    // (Containers/Basic/Text & Input/Data/Menu & Toolbar), built from real
    // newui::reflection data (each real class tagged "@reflect
    // category=...") rather than a hand-maintained list, per the user's
    // own proposal this session. MenuItem is deliberately not included -
    // the mockup itself flags it as needing to be dropped onto an
    // existing MenuBar/submenu specifically, which doesn't fit "double-
    // click appends to the design surface's own root" at all.
    class ToolboxRegistry
    {
    public:
        static const std::vector<ToolboxCategory>& categories();

        // Real icon file for a reflected class's own name() (e.g.
        // "Button" -> "Images/icons/toolbox/button.svg"), from the same
        // table Toolbox itself uses - "" if this class has no icon yet.
        // Shared with Document Outline, which shows instances of these
        // same classes.
        static const std::string& iconResourceNameFor(const std::string& className);

        // Whether view is a legitimate design-time drop target right now - has a real
        // newui::Layout attached (view->layout() != nullptr), the live signal that dropping a
        // child into it actually does something (the Layout will arrange it), rather than a
        // class-level @reflect category=containers tag. A bare SubView with no Layout set is
        // rejected - not a container yet, though it's expected to become one once a future
        // Properties-panel feature lets a Layout be added/changed/removed on it; RootViewProxy
        // already qualifies for free, since it has a real AnchorLayout from construction.
        // Shared by Workspace's own Toolbox-add wiring (nesting into the current selection)
        // and DesignerView's canvas drag-to-reparent hit-testing.
        static bool isContainer(newui::SubView* view);
    };
}
