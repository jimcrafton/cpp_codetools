#pragma once

#include "IdeContext.h"

#include <newui/controllers.h>

#include <string>

namespace codetools
{
    class CreateHostController;
    class ExplorerController;

    // New File (Ctrl+N, and a folder's menu in the explorer) and New Folder: the dialog; the create host does what it
    // was asked for.
    class NewFileController : public newui::Controller
    {
    public:
        // Adds file.newFile. After the documents', the explorer's and the create host's bind().
        void bind(IdeContext& context, CreateHostController& creator, ExplorerController& explorer);

        // Asks, with this folder filled in, and makes what was asked for.
        void newFile(const std::string& folder);
        void newFolder(const std::string& parent);

    private:
        // The active document's folder, else the opened one.
        std::string defaultFolder() const;

        IdeContext* context_ = nullptr;
        CreateHostController* creator_ = nullptr;
        ExplorerController* explorer_ = nullptr;
    };
}
