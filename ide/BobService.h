#pragma once

#include "IdeContext.h"

#include "BobClassEditBackend.h"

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

    // bob's front end for the whole IDE (docs/ide-bob-plan.md, "bobTooling"): one build::BobFrontEnd that has every .bob file
    // of the folder open, with the unsaved buffers' and the tabs' text over the disk's, so modules see each other as they are
    // now, without a build. BobLanguageController (the tabs) and BobClassesController (Symbols, diagrams) both ask it. It
    // starts when either first wants it. Handlers and delegates run on the UI thread.
    // A document bob crashed on, or didn't finish, is quarantined: left out until its text changes or tryAgain(). The second
    // crash of the session moves the analysis to a bobc process (docs/ide-bob-plan.md, "Crash containment as built").
    class BobService : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kPoll{ 200 };
        static constexpr std::chrono::milliseconds kAnswerWait{ 3000 };   // read()'s
        static constexpr std::size_t kMaxFiles = 2000;
        static constexpr std::size_t kCrashesHere = 2;       // that many, and bob leaves this process
        static constexpr std::size_t kMaxLostProcesses = 3;  // bobc processes gone without a document to blame; then bob is off
        static constexpr const char* kStoppedSource = "bob stopped";   // of the quarantined documents' rows in Problems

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
        // stopped() changed for some document.
        newui::Delegate<BobService> onStoppedChanged;

        void bind(IdeContext& context, ExplorerController& explorer, BuildController& build);
        // Where crash dumps go, for the folder being opened.
        void setCrashFolder(const std::filesystem::path& folder) { crashFolder_ = folder; }
        void start();      // needs the run loop
        void shutdown();   // before its clients': no handler runs after it

        // Someone needs answers: reads the folder and starts, if it hasn't.
        void want();
        bool running() const { return analysis_ != nullptr && analysis_->running(); }
        // Whether the folder's .bob files are still being found.
        bool reading() const { return wanted_ && !scanned_ && !folder_.empty(); }
        // Why it isn't running, for the user.
        std::string whyNot() const;
        // Whether there is a bob to ask at all.
        bool available() const;
        // Why this document is quarantined, for the user; empty when it isn't.
        std::string stopped(const std::string& path) const;
        // Analyzes a quarantined document again, as it is.
        void tryAgain(const std::string& path);
        // The folder as a class edit's check reads it.
        BobFolder folderForCheck() const;
        // Changes with every document's text and when it starts or stops.
        std::uint64_t revision() const { return revision_; }

        // The open tabs' texts, by path: they win over the buffers' and the disk's.
        void setTabs(const std::map<std::string, Text>& tabs);
        // onChecked again for a document, though nothing changed.
        void recheck(const std::string& path);
        bool inFolder(const std::string& path) const;

        // By key(). Null when it isn't open here (yet).
        const Document* document(const std::string& path) const;
        const std::map<std::string, Document>& documents() const { return documents_; }
        static std::string key(const std::string& path);

        // As build::BobFrontEnd's; dropped when the analysis is started again meanwhile.
        void definition(const std::string& path, std::size_t line, std::size_t column, build::BobFrontEnd::DefinitionHandler handler);
        void hover(const std::string& path, std::size_t line, std::size_t column, build::BobFrontEnd::HoverHandler handler);
        void outline(const std::string& path, build::BobFrontEnd::OutlineHandler handler);
        void semanticTokens(const std::string& path, build::BobFrontEnd::TokensHandler handler);
        void classes(const std::string& path, build::BobFrontEnd::ClassesHandler handler);
        void complete(const std::string& path, std::size_t line, std::size_t column, build::BobFrontEnd::CompleteHandler handler);

        void references(const std::string& path, std::size_t line, std::size_t column, build::BobFrontEnd::ReferencesHandler handler);
        void prepareRename(const std::string& path, std::size_t line, std::size_t column, build::BobFrontEnd::PrepareRenameHandler handler);
        // The edits are into the documents as document() has them; a file that changed meanwhile makes it a refusal.
        void rename(const std::string& path, std::size_t line, std::size_t column, const std::string& newName,
                    build::BobFrontEnd::RenameHandler handler);
        // The same, waited for on the UI thread (a class view's rename), from exactly `text` in the file. False: `error` says why.
        bool renameNow(const std::string& path, const std::string& text, std::size_t line, std::size_t column, const std::string& newName,
                       build::BobRename& renamed, std::string& error);
        // The open documents are brought up to date with the buffers and tabs now.
        void refresh() { sync(); }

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
        bool restart();
        void stopAnalysis();
        build::BobContainment containment(std::function<void(const build::BobFault&)> onFault) const;
        void takeFault(const build::BobFault& fault);
        void takeCheckFaults();
        // Another crash: true when it was the one that moves bob out of this process.
        bool countCrash();
        // False when the document has gone or changed since.
        bool quarantine(const build::BobFault& fault);
        void showStopped(const std::string& path, bool stopped);
        void release(const std::string& key);
        void sync();
        void setText(const std::string& path, const Text& text);
        // Whether the edits still fit the documents' texts.
        bool current(const build::BobRename& renamed) const;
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
        std::filesystem::path bobcServing_;   // the one a separate process was last chosen with
        std::string bobcChecked_;         // the bobc compareFrontEnds() last asked, with its time
        std::map<std::string, Document> documents_;
        std::int64_t nextVersion_ = 1;
        std::uint64_t run_ = 0;
        std::uint64_t revision_ = 0;
        std::string failure_;             // the last one said: not again
        build::Process versionProcess_;
        struct Quarantined
        {
            std::string path;
            std::size_t hash = 0;         // its text's
            std::string note;
            bool shown = false;           // Problems has its row
        };
        std::map<std::string, Quarantined> quarantined_;   // by key(); kept when another folder opens
        std::filesystem::path crashFolder_;
        std::size_t crashes_ = 0;         // this session's, in this process
        std::size_t lostProcesses_ = 0;
        bool movedOut_ = false;           // after kCrashesHere: a bobc process for the rest of the session
        bool separate_ = false;           // that, or the option
        std::chrono::milliseconds timeLimit_{ 0 };
        std::string cannotStart_;         // why, for whyNot()
        std::shared_ptr<BobFaults> checkFaults_ = std::make_shared<BobFaults>();   // class edits' checks run on other threads
        std::unique_ptr<build::BobFrontEnd> analysis_;   // last: its threads end first
    };
}
