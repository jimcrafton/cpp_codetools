#pragma once

#include "IdeContext.h"
#include "ToolbarsController.h"

#include <build/session.h>

#include <ProblemList.h>

#include <newui/controllers.h>
#include <newui/text.h>
#include <newui/delegate.h>
#include <newui/models.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    class CppEditor;
}

namespace newui
{
    class Button;
    class Label;
    class TableView;
    class TextControl;
}

namespace codetools
{
    // Problems rows: severity, code, description, file, line. Errors and warnings only.
    class ProblemsTableModel : public newui::TableModel
    {
    public:
        void set(const std::vector<build::Diagnostic>& all);
        const std::vector<build::Diagnostic>& rows() const { return rows_; }
        // What set() was given, notes included.
        const std::vector<build::Diagnostic>& all() const { return all_; }

        std::size_t rowCount() const override { return rows_.size(); }
        std::size_t columnCount() const override { return 5; }
        std::string columnTitle(std::size_t column) const override;
        std::any value(const std::any& key = std::any()) override;

    private:
        std::vector<build::Diagnostic> all_;
        std::vector<build::Diagnostic> rows_;
    };

    // The build (docs/ide-plan.md, I-3/I-4): the "build" panel (the output), the "problems" panel, the build.* commands and
    // their toolbar with the preset and target lists. The work runs in a build::BuildSession, which MCP drives too;
    // this polls it.
    class BuildController : public newui::Controller
    {
    public:
        static constexpr int kPollMs = 100;
        static constexpr float kPresetWidth = 200.0f;   // of the toolbar's lists
        static constexpr float kTargetWidth = 200.0f;
        static constexpr float kHostWidth = 150.0f;
        static constexpr std::size_t kMaxOutputChars = 2u << 20;   // older text is dropped past this

        BuildController();
        ~BuildController() override;

        void bind(IdeContext& context);
        // The Build toolbar. After bind().
        ToolbarSpec toolbar();
        // Where to build: this computer, or the connected host. There only while there is a choice.
        ToolbarSpec hostToolbar();

        // The host that can be built on (HostWorkController says; docs/remote-host-plan.md, RH-3); empty: none any more. A connection made again
        // is another one: what was built on it before goes back to this computer.
        void offerHost(const std::string& name);
        bool onHost() const;
        // Its builds belong on a host, also while that isn't connected: only the user starts them.
        bool buildsThere() const;
        // The user may pick this computer or a host; a host's folder is built there only.
        bool picksHost() const { return livesOn_.empty(); }
        std::string hostName() const;
        // Why the open folder, a host's, can't be built now; empty: it can.
        std::string waitsForHost() const;
        // Only the user picks it. False when it can't be now.
        bool buildOnHost(bool host);
        // The selected preset's build folder on this computer, also while the host is chosen.
        std::filesystem::path localBuildDir() const { return !onHost() ? session_.binaryDir() : livesOn_.empty() ? compileDatabase_ : std::filesystem::path(); }
        // Starts polling the session (needs the run loop).
        void start();
        // Cancels a run and lets go of the views (the window is closing).
        void shutdown();

        // The open folder changed: its presets are read. livesOn: the host it is the copy of (File > Open Folder on Host), which alone builds its CMake
        // project, in the folder there.
        void setFolder(const std::string& folder, const std::string& livesOn = {});
        // The preset to select when a folder offers it (the session's, or what the user picked last).
        void setPreferredPreset(const std::string& id) { preferred_ = id; }
        // This computer's.
        std::string selectedPreset() const { return !livesOn_.empty() && !session_.backend() ? preferred_ : usesHostPreset() ? localPreset_ : session_.selected(); }
        bool select(const std::string& id);
        // The target to build ("" = all): what the user picked last, applied whenever the preset's targets have it.
        void setPreferredTarget(const std::string& name) { preferredTarget_ = name; }
        const std::string& preferredTarget() const { return preferredTarget_; }
        bool selectTarget(const std::string& name);

        // Saves the open documents, re-reads the presets and starts the action; false (and why) when it cannot start.
        bool run(build::Action action, const std::string& target, std::string& error);
        // Installer Settings...: makes or changes the folder's installer settings, or names another file for them. False when nothing was saved.
        bool editInstallerSettings();
        build::BuildSession& session() { return session_; }

        // Problems from a language's analysis of one open document as it is typed (bob: bobc --serve), listed after the
        // class edits' and before the build's (a build problem the same as one of them is left out). Each call replaces
        // that source's problems for the file; an empty list clears them.
        void setLiveProblems(const std::string& source, const std::filesystem::path& file, std::vector<build::Diagnostic> problems);
        // Applies a problem's fix that has a range in its file's editor (opened if need be), as one undo step. False, with
        // `why`, when the fix has no range or the text there is no longer what it was reported against.
        bool applyFix(const build::Diagnostic& problem, std::size_t fix, std::string& why);
        // Edit > Quick Fix (Ctrl+., the margin's light bulb): the fixes of the problems on the active editor's caret line, as a
        // menu, and "Fix all" for one that several problems of the file have. A fix for text that has changed is left out.
        void showQuickFixes(std::optional<std::size_t> line = std::nullopt);   // 0-based; none: the caret's

        // The open files' problems as typed, then the last build's others. Any thread.
        std::vector<build::Diagnostic> problems() const;
        // What the Problems list was made from, notes included, and its selected row (counting errors and warnings only).
        std::vector<build::Diagnostic> shownDiagnostics() const;
        std::optional<std::size_t> selectedProblem() const;
        // The last build has errors, and none is running.
        bool hasErrorsToFix() const;

        // The selected preset's build folder is another one, or a run in it has just ended.
        newui::Delegate<BuildController, const std::string&> onBuildTreeChanged;
        // A run is about to start; the documents are saved.
        newui::Delegate<BuildController> onStarting;
        // The backend that builds the open folder on the host offered.
        newui::Delegate<BuildController, std::shared_ptr<build::Backend>&> onMakeHostBackend;
        // Open C++ files are compiled another way now: on a host, or here again, or with other headers.
        newui::Delegate<BuildController> onCompileCommandsChanged;
        // The session changed (a run's output, the presets, the folder's build system or its files): look again.
        newui::Delegate<BuildController> onSessionChanged;
        // A run has ended, its output and problems shown.
        newui::Delegate<BuildController, const build::Status&> onRunFinished;

    protected:
        void beforeDestruction() override;

    private:
        void poll();
        void watchBobProject();
        // The Tools and Directories options: to the builds, and the include folders to the editors.
        void applyDirectories();
        // "Create bob.json5": a draft from the folder's bob files, as an unsaved tab.
        void createBobProject();
        void buildInstaller();   // asks for the settings first when there is no installer.json5
        std::filesystem::path installerConfig() const;
        std::filesystem::path installerFile() const;   // where the selected preset's MSI is made
        void showInstaller();
        // The toolbar's lists, from the session; true when something in them changed.
        bool syncPresets();
        bool syncTargets();
        std::vector<std::string> hostRows() const;
        void leaveHost();   // builds here again
        void readFolder(const std::filesystem::path& folder);   // its build system and presets, again or for the first time
        bool usesHostPreset() const { return onHost() && livesOn_.empty(); }   // else there is one choice, kept with the folder
        void appendOutput(const std::vector<std::string>& lines);
        void openProblem(std::size_t row);
        // The build's errors and warnings in the open editors. Each preset keeps its last build's until it is built again.
        void collectMarks(const build::Status& status, const std::vector<build::Diagnostic>& problems);
        void showMarks();
        static std::wstring markKey(const std::filesystem::path& file);
        void showRunning(bool running);
        void updateFixButtons();   // "Fix with Claude" needs a selected problem, "Fix build errors" an error, "Apply fix" a fix
        struct Choice
        {
            build::Diagnostic problem;
            std::size_t fix = 0;
        };
        // The fixes on a 0-based line of the editor's text that still fit it. `key`: markKey() of its file.
        std::vector<Choice> fixesOn(const CodeToolsVsix::CppEditor& editor, const std::wstring& key, std::size_t line) const;
        // Where the fix goes in the text; nothing when the text there is no longer what it was made for.
        static std::optional<newui::text::TextRange> placeOf(const newui::text::PieceTree& text, const build::FixIt& fix);
        static std::string fixLabel(const build::FixIt& fix);
        // The file's fixes for problems like this one (the same but for the names in them), when there are several.
        std::vector<build::FixIt> fixesLike(const CodeToolsVsix::CppEditor& editor, const std::wstring& key, const build::Diagnostic& problem) const;
        static std::string kindOf(const build::Diagnostic& problem);
        // How many were made; the rest had changed since.
        std::size_t applyFixes(CodeToolsVsix::CppEditor& editor, const std::vector<build::FixIt>& fixes);
        void reportFixed(std::size_t places, std::size_t files);
        void fixEverywhere(const build::Diagnostic& problem);   // in every open file, each its own undo step
        std::vector<std::pair<std::wstring, CodeToolsVsix::CppEditor*>> openEditors() const;   // with their paths
        void updateFixMarks();      // the active editor's light bulbs, on the lines on its screen
        void updateFixMarksSoon();
        void connectFixMarks();
        static std::optional<std::size_t> rangedFix(const build::Diagnostic& problem);   // its first fix with a range

        IdeContext* context_ = nullptr;
        build::BuildSession session_;
        std::string directoryLists_;   // the options applyDirectories() last read
        std::string preferred_;
        std::string preferredTarget_;
        std::string offeredHost_;
        std::string livesOn_;
        bool waitsForHost_ = false;  // livesOn_ would build it, and isn't connected
        bool hostGone_ = false;      // the connection the host's backend has: as soon as nothing runs, builds are here again
        std::string localPreset_;    // while onHost(): what is selected here
        std::string hostPreset_;     // what the user picked last there
        std::filesystem::path compileDatabase_;   // what cpptools::setProjectCompileDatabase was last told
        std::filesystem::path compileRoot_;
        build::HostEditing hostEditing_;          // what the editors were last given for the host
        void showHostEditing();
        // bob.json5 as last seen (B-2): made, edited or removed, the folder's backend is found again.
        std::filesystem::path bobProjectFolder_;
        std::optional<std::filesystem::file_time_type> bobProjectStamp_;
        std::vector<std::string> targetNames_;   // the target list's rows; "" = all
        std::uint64_t seenVersion_ = 0;
        static constexpr std::uint64_t kNoVersion = ~std::uint64_t(0);   // poll() reads the session again
        std::size_t nextLine_ = 0;
        std::size_t shownRun_ = 0;   // Status::firstLine of the run the output shows
        std::size_t seenProblems_ = static_cast<std::size_t>(-1);
        std::vector<build::Diagnostic> editProblems_;   // the class edits' checks found these (listed first)
        mutable std::mutex liveMutex_;   // guards live_
        std::map<std::pair<std::string, std::wstring>, std::vector<build::Diagnostic>> live_;   // by source and markKey()
        std::map<std::wstring, std::vector<build::Diagnostic>> fixableProblems_;   // the shown ones with a fix that has a place, by markKey()
        bool fixMarkDue_ = false;
        std::vector<std::string> choiceIds_;
        struct PresetMarks
        {
            std::uint64_t run = 0;
            std::size_t collected = 0;   // how many of the run's diagnostics are in files
            std::map<std::wstring, std::vector<CodeToolsVsix::BuildProblem>> files;   // by markKey()
        };
        std::map<std::string, PresetMarks> marks_;   // by preset id
        std::uint64_t markRuns_ = 0;
        std::size_t markedRun_ = static_cast<std::size_t>(-1);   // Status::firstLine of the run marks_ has last
        bool wasRunning_ = false;
        bool updating_ = false;
        std::optional<std::size_t> presetRow_;   // selected, in choiceIds_
        std::optional<std::size_t> targetRow_;   // selected, in targetNames_
        bool shownRunning_ = false;
        std::pair<bool, bool> fixable_{ false, false };   // a problem is selected, there are errors: as last announced
        std::vector<std::string> presetRows_;   // what the lists show, as choiceIds_ and targetNames_
        std::vector<std::string> targetRows_;

        // Owned by the panels' view trees.
        newui::Label* statusLabel_ = nullptr;
        newui::TextControl* output_ = nullptr;
        newui::Label* problemsSummary_ = nullptr;
        newui::TableView* problemsView_ = nullptr;
        ProblemsTableModel* problemsModel_ = nullptr;
        newui::Button* createBobButton_ = nullptr;
        newui::Button* fixButton_ = nullptr;
        newui::Button* fixAllButton_ = nullptr;
        newui::Button* applyFixButton_ = nullptr;
        newui::Button* cancelButton_ = nullptr;   // shows while something runs
    };
}
