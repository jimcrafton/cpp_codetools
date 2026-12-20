#pragma once

#include <string>

namespace CodeToolsVsix
{
    // The component that holds a .newui's event handlers: one of the root view's components whose class is the
    // application's own (a newui::ComponentProxy at design time) or a newui::RootController. Nothing about it is
    // special in the file - it is an entry of the root view's "components" like any other:
    //   components: [ { type: "SaveDialogController", name: "saveDialogController" } ]
    // Its header is found from its class (DesignerView::classHeader()), as any class's is.
    struct ControllerRef
    {
        std::string className;
        std::string header;   // relative to the .newui's folder ('/'-separated), or absolute
        std::string name;     // the component's name

        // What an event wired to one of its methods records: "<name>@<className>.<method>".
        std::string descriptorPrefix() const { return name + "@" + className + "."; }

        bool operator==(const ControllerRef& other) const
        {
            return className == other.className && header == other.header && name == other.name;
        }
    };
}
