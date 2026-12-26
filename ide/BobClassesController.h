#pragma once

#include "BobClassEditBackend.h"
#include "IdeContext.h"

#include <newui/controllers.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace newui
{
    class RunLoop;
}

namespace codetools
{
    class ExplorerController;

    class BobService;

    // bob's classes for the Symbols view and the diagrams (docs/class-view-plan.md section 7, CL-6), from BobService's
    // documents: every .bob file of the folder. A file with a syntax error keeps its last clean classes.
    class BobClassesController : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kPoll{ 200 };
        static constexpr std::chrono::milliseconds kPublishPause{ 80 };   // answers coming in together are published once

        void bind(IdeContext& context, ExplorerController& explorer, BobService& bob);
        void start();      // needs the run loop
        void shutdown();   // before the window closes

    protected:
        void beforeDestruction() override;

    private:
        struct Document
        {
            std::int64_t checkedVersion = 0;   // the version the last diagnostics were for
            bool syntaxError = false;          // in that version
            std::vector<build::BobType> types;
            bool clean = false;                // of a text without syntax errors
        };

        void folderChanged();
        void poll();
        void showNote(const std::string& note);   // at the top of Symbols; empty: none
        void checked(const build::BobDiagnostics& diagnostics);
        void takeClasses(const std::string& key, std::int64_t version, const std::vector<build::BobType>& types);
        void publishSoon();
        void publish();
        void answerClassesNow(const std::vector<std::pair<std::string, std::string>>& buffers);

        ExplorerController* explorer_ = nullptr;
        BobService* bob_ = nullptr;
        newui::RunLoop* loop_ = nullptr;
        bool wanted_ = false;   // classes were wanted since the folder opened
        std::map<std::string, Document> documents_;   // answered ones, by BobService::key()
        std::map<std::string, std::vector<classmodel::Type>> sent_;   // what the explorer has, by path
        bool publishing_ = false;
    };
}
