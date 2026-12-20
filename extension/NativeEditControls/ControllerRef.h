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

    // The format before the controller was a component: a top-level `controller: { class: "X", header: "X.h" }` key,
    // and delegates recorded as "this@X.method". The Designer converts such a file when it opens it.
    struct LegacyControllerKey
    {
        std::string className;
        std::string header;
    };

    // The file's old controller key; false if it has none (or isn't a cleanly parseable JSON5 object).
    bool readLegacyControllerKey(const std::string& newuiText, LegacyControllerKey& out);

    // newuiText without that key (json5::removeValue: its comma and line go too, everything else byte for byte).
    // Unchanged when there is no such key or the text doesn't parse cleanly.
    std::string withoutLegacyControllerKey(const std::string& newuiText);
}
