#pragma once

#include "IdeContext.h"

#include <cstdint>
#include <newui/controllers.h>
#include <newui/delegate.h>

#include <memory>
#include <chrono>
#include <string>
#include <utility>
#include <vector>

namespace CodeToolsVsix
{
    class ProjectExplorer;
    struct ClassSnapshot;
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
        // How long a class edit waits for the index to read a header it is about to edit.
        static constexpr std::chrono::milliseconds kIndexWait{ 250 };
        static constexpr std::size_t kMaxUnindexedFiles = 2000;   // scanned for a rename's old name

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

        // Class diagrams (CL-2): a new, empty one (File > New > Class Diagram); one showing a class and its relations (the
        // Symbols view's Show in New Diagram); a class added to one. The first two open an unsaved tab, named for a free
        // file in the folder, that nothing writes until it is saved: its path, or "" when it failed.
        std::string newClassDiagram();
        std::string showInNewDiagram(const std::string& classId);
        bool addToDiagram(const std::string& classId, const std::string& diagramPath);
        // The class model up to date now, these files read as (path, text) (the class tools, CL-5). Null while loading.
        std::shared_ptr<const CodeToolsVsix::ClassSnapshot> classesNow(const std::vector<std::pair<std::wstring, std::wstring>>& files);

        // openFolder() is about to show this folder; folder() is still the old one.
        newui::Delegate<ExplorerController, const std::string&> onFolderChanging;
        newui::Delegate<ExplorerController, const std::string&> onFolderChanged;
        // New File... and New Folder... on a folder of the Files view: that folder.
        newui::Delegate<ExplorerController, const std::string&> onNewFile;
        newui::Delegate<ExplorerController, const std::string&> onNewFolder;
        // The explorer itself, for what shows and changes the project (AddTargetController); null before bind() and after
        // shutdown().
        CodeToolsVsix::ProjectExplorer* explorer() const { return explorer_.get(); }

    protected:
        void beforeDestruction() override;

    private:
        IdeContext* context_ = nullptr;
        std::uint64_t problemsRun_ = 0;   // the class edits' diagnostics last shown on the rows
        std::unique_ptr<CodeToolsVsix::ProjectExplorer> explorer_;
        std::string folder_;
        // A file in the folder named `stem`.ctdiagram, or "stem 2.ctdiagram" and on when that's taken.
        // (Nor the name of an open tab: a new diagram's tab has no file yet.)
        std::string freeDiagramPath(const std::string& stem) const;
        // A new, unsaved diagram tab named after `stem`; `askName`: its first save asks where (Untitled).
        std::string openNewDiagram(const std::string& stem, const std::string& text, bool askName);
    };
}
