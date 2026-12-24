#pragma once

#include "IdeContext.h"

#include <newui/controllers.h>

#include <filesystem>

namespace codetools
{
    class CreateHostController;
    class ExplorerController;
    struct Session;

    // File > New Project: the dialog; the create host makes the project and opens it.
    class NewProjectController : public newui::Controller
    {
    public:
        // Adds file.newProject. After the explorer's and the create host's bind().
        void bind(IdeContext& context, CreateHostController& creator, ExplorerController& explorer, Session& session);

        void newProject();

    private:
        // The last one used, else the folder the open project is in, else Documents.
        std::filesystem::path defaultLocation() const;

        IdeContext* context_ = nullptr;
        CreateHostController* creator_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        Session* session_ = nullptr;   // the window's; outlives this
    };
}
