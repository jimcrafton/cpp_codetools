#pragma once

#include "IdeContext.h"

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <memory>
#include <string>

namespace CodeToolsVsix
{
    class ProjectExplorer;
}

namespace cpptools
{
    class ProjectIndex;
}

namespace codetools
{
    // The project explorer, as the "explorer" panel of the left dock. Opens what its rows name in the documents.
    class ExplorerController : public newui::Controller
    {
    public:
        ExplorerController();
        ~ExplorerController() override;

        // Adds the panel and file.openFolder.
        void bind(IdeContext& context);

        const std::string& folder() const { return folder_; }
        // The explorer's symbol index (what it has indexed so far); null before the panel exists.
        const cpptools::ProjectIndex* index() const;
        // Shows a folder (call once the run loop is pumping: the explorer works in the background).
        void openFolder(const std::string& folder);
        // The selected preset's build folder, for the Products view (ProjectExplorer::setBuildDir).
        void setBuildDir(const std::string& folder);
        // Stops the explorer before its views go.
        void shutdown();

        // openFolder() is about to show this folder; folder() is still the old one.
        newui::Delegate<ExplorerController, const std::string&> onFolderChanging;
        newui::Delegate<ExplorerController, const std::string&> onFolderChanged;

    protected:
        void beforeDestruction() override;

    private:
        IdeContext* context_ = nullptr;
        std::unique_ptr<CodeToolsVsix::ProjectExplorer> explorer_;
        std::string folder_;
    };
}
