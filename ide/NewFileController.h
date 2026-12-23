#pragma once

#include "IdeContext.h"
#include "NewFile.h"

#include <newui/controllers.h>

#include <memory>
#include <string>

namespace codetools
{
    class BuildController;
    class ExplorerController;

    // New File (Ctrl+N, and a folder's menu in the explorer) and New Folder: the dialog, then the files written, the
    // CMake edit, the tabs, and a configure when a target changed.
    class NewFileController : public newui::Controller
    {
    public:
        // Adds file.newFile. After the documents', the explorer's and the build's bind().
        void bind(IdeContext& context, BuildController& build, ExplorerController& explorer);

        // Asks, with this folder filled in, and makes what was asked for.
        void newFile(const std::string& folder);
        void newFolder(const std::string& parent);

    private:
        // The active document's folder, else the opened one.
        std::string defaultFolder() const;
        // The open project as CMake describes it; null for a folder it doesn't build or hasn't configured.
        std::shared_ptr<const cmakemodel::Model> cmake() const;
        void create(const NewFileRequest& request);
        // The .cpp listed in its target, then a configure. What to add to the status message.
        std::string addToTarget(const NewFileRequest& request);

        IdeContext* context_ = nullptr;
        BuildController* build_ = nullptr;
        ExplorerController* explorer_ = nullptr;
    };
}
