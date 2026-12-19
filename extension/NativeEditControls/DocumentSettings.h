#pragma once

#include <newui/models.h>

#include <string>

namespace CodeToolsVsix
{
    // The open document's own settings (a frame's title, ...): what Properties shows when nothing on the canvas or in
    // the component tray is selected. Owned by DesignerView; fires onChanged when a value changes.
    class DocumentSettings : public newui::Model
    {
    public:
        // Registers the class with reflection (once) so Properties can list and edit it.
        static void registerReflection();

        const std::string& title() const { return title_; }
        void setTitle(std::string title);

    private:
        std::string title_;
    };
}
