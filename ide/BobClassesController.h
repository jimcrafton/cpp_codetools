#pragma once

#include "BobClassEditBackend.h"
#include "IdeContext.h"

#include <newui/controllers.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace newui
{
    class RunLoop;
}

namespace codetools
{
    class BuildController;
    class ExplorerController;

    // bob's classes for the Symbols view and the diagrams (docs/class-view-plan.md section 7, CL-6): a `bobc --serve` of its
    // own that has every .bob file of the folder open (the open tabs' unsaved text over the disk's), so modules see each
    // other's types without a build. BobLanguageController's server, for the tabs, is not touched. It starts when the
    // explorer first wants classes. A file with a syntax error keeps its last clean classes.
    class BobClassesController : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kPoll{ 200 };
        static constexpr std::chrono::milliseconds kPublishPause{ 80 };   // answers coming in together are published once
        static constexpr std::chrono::milliseconds kAnswerWait{ 3000 };   // an edit's wait for bobc
        static constexpr std::size_t kMaxFiles = 2000;

        void bind(IdeContext& context, ExplorerController& explorer, BuildController& build);
        void start();      // needs the run loop
        void shutdown();   // before the window closes

    protected:
        void beforeDestruction() override;

    private:
        using Texts = std::map<std::string, std::shared_ptr<const std::string>>;   // by normalized path

        struct Document
        {
            std::int64_t version = 0;
            std::shared_ptr<const std::string> text;
            std::optional<build::BobServeOptions> options;
            std::int64_t checkedVersion = 0;   // the version the last diagnostics were for
            bool syntaxError = false;          // in that version
            std::vector<build::BobType> types;
            bool answered = false;             // types are an answer's
            bool clean = false;                // of a text without syntax errors
        };

        void folderChanged();
        void poll();
        void scan();         // reads the folder's .bob files on a worker
        void stopScan();
        bool ensureServer();
        void stopServer();
        void syncDocuments();
        void showNote(const std::string& note);   // at the top of Symbols; empty: none
        void sendText(const std::string& path, const std::shared_ptr<const std::string>& text);
        void askClasses(const std::string& path);
        void takeClasses(const std::string& path, std::int64_t version, const std::vector<build::BobType>& types);
        void publishSoon();
        void publish();
        // bobc's answers for `text` of `path`, waited for on the UI thread. False: `error` says why.
        bool answersFor(const std::string& path, const std::string& text, bobclasses::Source& source, bool& syntaxError, std::string& error);
        void answerClassesNow(const std::vector<std::pair<std::string, std::string>>& buffers);
        bool inFolder(const std::string& path) const;

        IdeContext* context_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        BuildController* build_ = nullptr;
        newui::RunLoop* loop_ = nullptr;

        std::string folder_;          // normalized, lower case, with a trailing '/'
        bool wanted_ = false;         // classes were wanted since the folder opened
        bool scanned_ = false;        // disk_ is the folder's
        bool stale_ = true;           // documents_ is to be brought up to date
        bool rescan_ = false;         // files changed during the scan
        unsigned unsavedVersion_ = 0;
        std::uint64_t buildVersion_ = 0;
        bool setupStale_ = true;      // the build or the settings changed: look for bobc again
        Texts disk_;
        std::thread scanThread_;
        std::shared_ptr<std::atomic<bool>> scanCancel_;   // set while one runs

        BobServeSetup setup_;
        std::unique_ptr<build::BobServer> server_;
        std::uint64_t serverRun_ = 0;   // answers of an older server are dropped
        std::string failedKey_;
        std::map<std::string, Document> documents_;
        std::map<std::string, std::vector<classmodel::Type>> sent_;   // what the explorer has
        bool publishing_ = false;
    };
}
