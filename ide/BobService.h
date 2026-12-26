#pragma once

#include "IdeContext.h"

#include <build/bobanalysis.h>
#include <build/process.h>

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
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

    // bob's front end for the whole IDE (docs/ide-bob-plan.md, "bobTooling"): one build::BobAnalysis that has every .bob file
    // of the folder open, with the unsaved buffers' and the tabs' text over the disk's, so modules see each other as they are
    // now, without a build. BobLanguageController (the tabs) and BobClassesController (Symbols, diagrams) both ask it. It
    // starts when either first wants it. Handlers and delegates run on the UI thread.
    class BobService : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kPoll{ 200 };
        static constexpr std::chrono::milliseconds kAnswerWait{ 3000 };   // read()'s
        static constexpr std::size_t kMaxFiles = 2000;

        using Text = std::shared_ptr<const std::string>;

        struct Document
        {
            std::string path;             // normalized, as answers name it
            std::int64_t version = 0;     // never used twice, also not after a restart
            Text text;
            std::optional<build::BobOptions> options;   // its own, for a uefi target's main file
        };

        // A document was checked: opened, changed, or something it imports changed. Always its current version.
        newui::Delegate<BobService, const build::BobDiagnostics&> onChecked;
        // Documents were closed.
        newui::Delegate<BobService> onDocumentsClosed;

        void bind(IdeContext& context, ExplorerController& explorer, BuildController& build);
        void start();      // needs the run loop
        void shutdown();   // before its clients': no handler runs after it

        // Someone needs answers: reads the folder and starts, if it hasn't.
        void want();
        bool running() const { return analysis_.running(); }
        // Why it isn't running, for the user.
        std::string whyNot() const;
        // Changes with every document's text and when it starts or stops.
        std::uint64_t revision() const { return revision_; }

        // The open tabs' texts, by path: they win over the buffers' and the disk's.
        void setTabs(const std::map<std::string, Text>& tabs);
        // onChecked again for a document, though nothing changed.
        void recheck(const std::string& path) { analysis_.checkFirst(path); }
        bool inFolder(const std::string& path) const;

        // By key(). Null when it isn't open here (yet).
        const Document* document(const std::string& path) const;
        const std::map<std::string, Document>& documents() const { return documents_; }
        static std::string key(const std::string& path);
        const build::BobOptions& options() const { return options_; }

        // As build::BobAnalysis's; dropped when the analysis is started again meanwhile.
        void definition(const std::string& path, std::size_t line, std::size_t column, build::BobAnalysis::DefinitionHandler handler);
        void hover(const std::string& path, std::size_t line, std::size_t column, build::BobAnalysis::HoverHandler handler);
        void outline(const std::string& path, build::BobAnalysis::OutlineHandler handler);
        void classes(const std::string& path, build::BobAnalysis::ClassesHandler handler);
        void complete(const std::string& path, std::size_t line, std::size_t column, build::BobAnalysis::CompleteHandler handler);

        struct Reading
        {
            std::vector<build::BobType> types;
            std::vector<build::BobOutlineItem> outline;
            bool syntaxError = false;
        };
        // The answers for exactly this text of the file, waited for on the UI thread. False: `error` says why.
        bool read(const std::string& path, const std::string& text, Reading& reading, std::string& error);

    protected:
        void beforeDestruction() override;

    private:
        using Texts = std::map<std::string, std::pair<std::string, Text>>;   // by key: the path and its text

        void folderChanged();
        void poll();
        void scan();         // reads the folder's .bob files on a worker
        void stopScan();
        void refreshOptions();
        void restart();
        void stopAnalysis();
        void sync();
        void setText(const std::string& path, const Text& text);
        std::optional<build::BobOptions> ownOptions(const std::string& path) const;
        // Says so when the project's bobc was built from other front end sources than this IDE.
        void compareFrontEnds();
        void say(const std::string& message);
        // Runs `call` on the UI thread unless the analysis was started again or stopped by then. Any thread.
        void later(std::uint64_t run, std::function<void()> call);

        IdeContext* context_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        BuildController* build_ = nullptr;
        newui::RunLoop* loop_ = nullptr;

        std::string folder_;          // key() of it, with a trailing '/'; empty: none open
        bool wanted_ = false;
        bool scanned_ = false;        // disk_ is the folder's
        bool stale_ = true;           // documents_ is to be brought up to date
        bool rescan_ = false;         // files changed during the scan
        unsigned unsavedVersion_ = 0;
        std::uint64_t buildVersion_ = 0;
        bool optionsStale_ = true;    // the build or the settings changed
        Texts disk_;
        Texts tabs_;
        std::thread scanThread_;
        std::shared_ptr<std::atomic<bool>> scanCancel_;   // set while one runs

        build::BobOptions options_;
        std::filesystem::path bobc_;      // the project's; empty: none found
        std::string bobcChecked_;         // the bobc compareFrontEnds() last asked, with its time
        std::map<std::string, Document> documents_;
        std::int64_t nextVersion_ = 1;
        std::uint64_t run_ = 0;
        std::uint64_t revision_ = 0;
        std::string failure_;             // the last one said: not again
        build::Process versionProcess_;
        build::BobAnalysis analysis_;     // last: its thread ends first
    };
}
