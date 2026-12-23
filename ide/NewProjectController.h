#pragma once

#include "IdeContext.h"

#include <newui/controllers.h>

#include <filesystem>

namespace codetools
{
    class BuildController;
    class ExplorerController;
    struct Session;

    // File > New Project: the dialog, then the template's files written, the new folder opened, configured, and its main
    // file shown.
    class NewProjectController : public newui::Controller
    {
    public:
        // Adds file.newProject. After the documents', the explorer's and the build's bind(). userTemplates: the user's own
        // templates, listed with the shipped ones ("" for none; never the opened folder's, which someone else may have made).
        void bind(IdeContext& context, BuildController& build, ExplorerController& explorer, Session& session,
                  const std::filesystem::path& userTemplates);

        void newProject();

    private:
        // The last one used, else the folder the open project is in, else Documents.
        std::filesystem::path defaultLocation() const;

        IdeContext* context_ = nullptr;
        BuildController* build_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        Session* session_ = nullptr;   // the window's; outlives this
        std::filesystem::path userTemplates_;
    };
}
