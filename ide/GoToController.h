#pragma once

#include "IdeContext.h"
#include "QuickPickController.h"
#include "WorkerThread.h"

#include <newui/controllers.h>

#include <atomic>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    struct SymbolEntry;
}

namespace codetools
{
    class ExplorerController;
    class LanguageController;
    class ReferencesController;

    // Go to Symbol in File (Ctrl+Shift+O), Go to Symbol in Workspace (Ctrl+T), Go to File (Ctrl+P) and the command palette
    // (Ctrl+Shift+P): what the quick pick picks from. Switch Header/Source (Alt+O) asks it only when it can't tell. Base: newui::Controller. Owner: the root view (createOwned).
    class GoToController : public newui::Controller
    {
    public:
        static constexpr std::size_t kMaxFiles = 100000;   // listed by Go to File
        static constexpr std::size_t kRecentCommands = 10;  // first in the palette, until the IDE closes
        static constexpr const char* kPaletteCommand = "view.commandPalette";

        // The other controllers are the window's, like this.
        void bind(IdeContext& context, QuickPickController& pick, ReferencesController& references, ExplorerController& explorer,
                  std::vector<LanguageController*> languages);
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        class FileSymbols;
        class WorkspaceSymbols;
        class Files;
        class Commands;
        class HeaderSource;

        void switchHeaderSource();
        std::vector<QuickPickItem> counterparts_;   // what the pick is among
        void openItem(const QuickPickItem& item);
        // As the quick pick shows a symbol; `withFile`: the detail names the file too.
        static QuickPickItem itemOf(const CodeToolsVsix::SymbolEntry& symbol, bool withFile);

        IdeContext* context_ = nullptr;
        QuickPickController* pick_ = nullptr;
        ReferencesController* references_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        std::vector<LanguageController*> languages_;
        std::vector<std::unique_ptr<QuickPickProvider>> providers_;
        unsigned switchAsked_ = 0;
        unsigned question_ = 0;   // a popup's: answers for an earlier one are dropped
        std::shared_ptr<std::atomic<bool>> cancelList_;   // the files being listed
        WorkerThread worker_;
    };
}
