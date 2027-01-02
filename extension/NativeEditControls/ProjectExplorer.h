#pragma once

#include "HoverTooltip.h"

#include <newui/controllers.h>
#include <newui/controls.h>
#include <newui/delegate.h>
#include <newui/filewatcher.h>
#include <newui/runloop.h>
#include <newui/segmentedcontrol.h>

#include <atomic>
#include <optional>
#include <mutex>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <chrono>
#include <thread>
#include <vector>

#include "ExplorerAnalysis.h"
#include "ExplorerClasses.h"
#include "ExplorerModel.h"
#include "MemberEditMenu.h"
#include "ProjectModel.h"

namespace cmakemodel { struct Model; }
namespace cpptools { class ProjectIndex; class IncludeGraph; }

namespace CodeToolsVsix
{
    class WorkspaceInfo;

    enum class ExplorerMode
    {
        Files = 0,
        Symbols = 1,
        Products = 2,
        Analysis = 3,
    };

    // The C++ project explorer: a root bar, a Files / Symbols / Products / Analysis switch, a filter box, a
    // tree and a status line. Its chrome is explorer.newui; the switch and the tree are added in code. Given a
    // folder (setRoot) it reads the CMake build tree and indexes the project's files on a background thread,
    // refreshing the views as results arrive. It belongs on one thread (the edit thread) and talks to the
    // host only through the open handler - it knows nothing of VS.
    class InlineEditField;

    // What is asked of a product in the Products view.
    enum class ProductAction { Debug, Run, Profile, Build, LaunchSettings, MakeStartup };

    class ProjectExplorer
    {
    public:
        // Called when a row is activated: open `path`, at `line` (1-based) or just the file when 0. Return
        // whether anything opened.
        // What to highlight once it opens (see ExplorerNode): endColumn > 0, the exact text line:column..endLine:endColumn;
        // else endLine >= line, those whole lines; else nothing.
        using OpenHandler = std::function<bool(const std::string& path, std::size_t line, std::size_t endLine,
                                               std::size_t column, std::size_t endColumn)>;

        // Loads explorer.newui into `host`, which owns it and lays it out filling itself. loaded() says whether
        // that worked; nothing else is usable if it did not.
        explicit ProjectExplorer(newui::View& host);
        ~ProjectExplorer();
        ProjectExplorer(const ProjectExplorer&) = delete;
        ProjectExplorer& operator=(const ProjectExplorer&) = delete;

        bool loaded() const { return view_ != nullptr; }

        void setOpenHandler(OpenHandler handler) { open_ = std::move(handler); }

        // The folder to explore ("" - nothing open). Starts reading the build tree and indexing, in the
        // background unless setBackground(false).
        void setRoot(const std::string& folder);
        const std::string& root() const { return root_; }
        // The build folder the host uses (its selected preset's); it need not exist yet. Call it after setRoot, which
        // forgets it, and again when the host has configured or built: the project is read again if CMake's description
        // of it is new. Until that folder is configured, the usual places are searched.
        void setBuildDir(const std::string& folder);

        void setMode(ExplorerMode mode);
        ExplorerMode mode() const { return mode_; }

        // Analysis's sub-tab, and the Includes tab's two ways of looking: by cost, or file by file.
        void setAnalysisTab(AnalysisTab tab);
        AnalysisTab analysisTab() const { return analysisTab_; }
        void setIncludeView(IncludeView view);
        IncludeView includeView() const { return includeView_; }

        // The file the user is working in; Macros shows its macros. "" - none open.
        void setActiveFile(const std::string& path);
        // Where the caret is in the active C++ editor (1-based line): with Follow caret on, Symbols selects the class or
        // member there.
        void setCaret(const std::string& path, std::size_t line);

        // The class view (docs/class-view-plan.md §3.1). The model is updated and the Symbols tree built on the Symbols
        // worker; the UI thread reads only what was published to classView() (an immutable ClassSnapshot).
        ClassViewModel* classView() const { return classView_; }
        const SymbolsOptions& symbolsOptions() const { return symbolsOptions_; }
        void setSymbolsOptions(const SymbolsOptions& options);
        bool followsCaret() const { return followCaret_; }
        void setFollowsCaret(bool follow);
        // The context menu's commands on the row at `path`; false when the row has nothing for it.
        bool goToDeclaration(const std::vector<std::size_t>& path);
        bool goToDefinition(const std::vector<std::size_t>& path);
        bool findDerivedClasses(const std::vector<std::size_t>& path);
        // The types of another language's files (bob, CL-6), read by whoever runs that language's tools: each file whose types
        // changed, with all it declares now (none: the file is gone). Paths as ProjectIndex::normalizePath writes them. The
        // folder changing forgets them.
        void provideTypes(const std::string& language, std::map<std::string, std::vector<classmodel::Type>> byFile);
        // Why another language's types are missing (its compiler isn't found), said at the top of Symbols; empty: nothing to say.
        void setTypesNote(const std::string& note);
        // Whether the Symbols view or a diagram shows classes now.
        bool classesWanted() const;
        // classesNow() is about to answer: provideTypes() what these (path, text) buffers change, before returning.
        newui::Delegate<ProjectExplorer, const std::vector<std::pair<std::string, std::string>>&> onClassesNow;
        // Files under the root changed on disk (what watchIgnores() leaves).
        newui::Delegate<ProjectExplorer, const newui::FileWatcher::Changes&> onDiskChanges;
        // Class diagrams (CL-2): the Symbols context menu asks the host to show a class in a new diagram, or to add it
        // to one of the folder's (diagramFiles()). Ids are class ids, as in the snapshot.
        newui::Delegate<ProjectExplorer, const std::string&> onShowInNewDiagram;
        newui::Delegate<ProjectExplorer, const std::string&, const std::string&> onAddToDiagram;   // class id, diagram path
        // Class edits (CL-3a): Ctrl+Z in Symbols, or its "Undo Last Class Edit", asks the host to undo the last one;
        // the query says what that is ("" for none, so no menu entry).
        newui::Delegate<ProjectExplorer> onUndoClassEdit;
        newui::Delegate<ProjectExplorer, std::string&> onClassEditUndoLabel;
        // Member edits (CL-3b), as in ClassDiagramCanvas: the request, the back end for a language, a member's comment.
        newui::Delegate<ProjectExplorer, const MemberEditRequest&> onMemberEdit;
        // Query (request, error): the edit made now, its refusal in `error` (Add Class from a namespace or folder row
        // keeps its name field open with the reason, CL-3d).
        newui::Delegate<ProjectExplorer, const MemberEditRequest&, std::string&> onMemberEditNow;
        newui::Delegate<ProjectExplorer, const std::string&, const ClassEditBackend*&> onBackendWanted;
        newui::Delegate<ProjectExplorer, const std::string&, const std::string&, MemberText, std::string&> onMemberTextWanted;
        // New File... and New Folder... on a folder of the Files view, or on the space under its rows (the root): the folder.
        // The menu has them only while something listens.
        newui::Delegate<ProjectExplorer, const std::string&> onNewFile;
        // Version control's part of the Files view: what it says about the files (null: nothing), and what it adds to a
        // file's or folder's menu. Query: the entries, for the path; then the one picked.
        void setFileStates(std::shared_ptr<const ExplorerFileStates> states);
        struct FileMenuEntry
        {
            std::string id;
            std::string label;
        };
        newui::Delegate<ProjectExplorer, const std::string&, std::vector<FileMenuEntry>&> onFileMenu;
        newui::Delegate<ProjectExplorer, const std::string&, const std::string&> onFileMenuPicked;   // path, id
        newui::Delegate<ProjectExplorer, const std::string&> onNewFolder;
        // Query (where, name, error): a Products row's "+" was given a name; `error` keeps the name field open with the
        // reason. The "+"es show only while something listens.
        newui::Delegate<ProjectExplorer, const ProjectAdd&, const std::string&, std::string&> onAddToProject;
        // A program in the Products view (an application or a test), by name: started, built, ... Its menu and the row's
        // buttons are there only while something listens.
        newui::Delegate<ProjectExplorer, const std::string&, ProductAction> onRunProduct;
        // The program the selected row stands for (the row, or the product it is part of); "" for none, and in the other views.
        std::string selectedProduct() const;
        // The user is working here: the keyboard is in the explorer. Menus and toolbars leave it where it is.
        bool hasFocus() const;
        // What the Products view shows: a build system's model, owned by the caller; null for the explorer's own (CMake's
        // description of the folder, read only).
        void setProjectModel(ProjectModel* model);
        ProjectModel* projectModel() const { return project_; }
        InlineEditField* inlineEditor() const { return inline_; }   // the in-place name editor, null until first used
        std::vector<std::string> diagramFiles() const;   // the folder's .ctdiagram files, sorted
        const std::string& activeFile() const { return activeFile_; }
        // What Macros covers: the active file, or every file in its folder (the project folder with none open).
        void setMacroScope(MacroScope scope);
        MacroScope macroScope() const { return macroScope_; }

        void setFilter(const std::wstring& text);
        std::wstring filter() const;

        // The info view (what the "i" button toggles): timings, folder sizes and counts in place of the tree.
        void setInfoShown(bool shown);
        bool infoShown() const { return showInfo_; }
        const ProjectStats& stats() const { return stats_; }

        // What a batch of disk changes asks of the explorer: `full` re-reads everything (a file was added,
        // removed or renamed, CMake inputs changed, or events were lost); otherwise `modified` are the
        // source and header files whose contents changed.
        struct DiskChanges
        {
            bool full = false;
            std::set<std::string> modified;
            bool any() const { return full || !modified.empty(); }
        };
        // Where the index caches are kept: the folder given here, else %LOCALAPPDATA%/codetools++/index. Tests point it
        // somewhere they delete after.
        static void setCacheFolder(const std::string& folder);
        static DiskChanges summarizeChanges(const newui::FileWatcher::Changes& changes);
        // Whether a change at `path` under `root` is of no interest: inside a dot, build or dependency
        // folder, or a build-output or temp file.
        static bool watchIgnores(const std::string& root, const std::string& path);
        // The newest CMake File API index in `replyDir` (its "reply" folder's parent: <build>/.cmake/api/v1), by
        // file name; "" if there is none. A new one means CMake configured again.
        static std::string latestReplyIndex(const std::string& replyDir);

        // What a double-click on the row at `path` does. False if the row opens nothing.
        bool activate(const std::vector<std::size_t>& path);

        // Index and CMake work on the calling thread instead of a background one - for tests, which have no
        // run loop to deliver results.
        void setBackground(bool background) { background_ = background; }
        // Waits for background work to finish and applies what it found.
        void waitForIndexing();

        // The line under the tree ("253 files, 5091 symbols").
        std::string statusText() const;
        std::string rootName() const;
        std::string rootPath() const;

        ExplorerTreeModel* model() const { return model_; }
        newui::TreeView* treeView() const { return tree_; }
        newui::SegmentedControl* modeControl() const { return modeControl_; }
        newui::SegmentedControl* analysisControl() const { return analysisControl_; }
        newui::SegmentedControl* includeViewControl() const { return includeViewControl_; }
        newui::SegmentedControl* macroScopeControl() const { return macroScopeControl_; }
        newui::SegmentedControl* cardStepsControl() const { return cardSteps_; }
        newui::View* cardHost() const { return cardHost_; }

        // The detail pane grows with a plain-text card, so a long list is not cut off: its height is the title and
        // button plus a line height per line of text, kept between these.
        static constexpr float kCardMinHeight = 190.0f;
        static constexpr float kCardMaxHeight = 340.0f;
        static constexpr float kCardLineHeight = 17.0f;
        static constexpr float kCardChromeHeight = 64.0f;   // title, button, spacing and the text area's padding
        newui::TextControl* cardText() const { return cardText_; }
        newui::TextField* filterField() const { return filter_; }
        const cpptools::ProjectIndex& index() const { return *index_; }
        // The same, for a worker that may outlast this.
        std::shared_ptr<cpptools::ProjectIndex> sharedIndex() const { return index_; }
        // The folder is still being read: the index doesn't have every file yet.
        bool isLoading() const { return loading_; }
        // Has the index read `text` for `path` now (a class edit about to rely on its extents), waiting at most `wait`;
        // false when it took longer (it finishes anyway, and the Symbols job catches up as usual).
        bool indexNow(const std::string& path, const std::string& text, std::chrono::milliseconds wait);
        // The class model brought up to date here (UI thread), with `buffers` (path, text) read as they are now: what the
        // class tools read between the operations of one call (CL-5). Null while the folder is still loading.
        std::shared_ptr<const ClassSnapshot> classesNow(const std::vector<std::pair<std::string, std::string>>& buffers);
        // The folder's C and C++ files the index doesn't read (a rename lists their uses), at most `limit`.
        std::vector<std::string> unindexedFiles(std::size_t limit) const;
        static std::vector<std::string> unindexedFilesIn(const std::string& root, const cpptools::ProjectIndex& index, std::size_t limit);
        const cmakemodel::Model* cmake() const { return cmake_.get(); }
        std::shared_ptr<const cmakemodel::Model> cmakeShared() const { return cmake_; }

        // Indexes one file of the project again, though it hasn't changed on disk.
        void readAgain(const std::string& path);

    private:
        struct Alive;
        struct Found;
        struct ClassWork;
        struct ClassInput;
        struct FileProducts;
        struct FileProblems;
        struct TreeState;

        newui::SyncReturn handleModeChanged(newui::SegmentedControl& sender);
        newui::SyncReturn handleAnalysisTabChanged(newui::SegmentedControl& sender);
        newui::SyncReturn handleIncludeViewChanged(newui::SegmentedControl& sender);
        newui::SyncReturn handleMacroScopeChanged(newui::SegmentedControl& sender);
        newui::SyncReturn handleConfigChanged(newui::SegmentedControl& sender);
        void updateConfigChoices(const std::vector<TemplateFile>& files);
        newui::SyncReturn handleSelectionChanged(newui::TreeView& sender);
        newui::SyncReturn handleCardStepChanged(newui::SegmentedControl& sender);
        void showCard(const std::shared_ptr<const ExplorerCard>& card);
        void showCardStep(std::size_t index);
        void showCardSpans(const ExplorerCard& card);
        void openIncludeGraph();
        void expandAll(const std::vector<std::size_t>& path, const ExplorerNode& node);
        // Starts analyzing the files for `key` on a worker (or here, with no run loop); rebuild() runs when it is done.
        // True when the result is already there (no worker: it ran here).
        bool requestMacros(const std::string& key, const std::vector<std::string>& files);
        ExplorerNode buildMacroView(const std::string& filter);
        void stopMacroWork(bool wait = true);
        // The same for the Templates tab.
        bool requestTemplates(const std::string& key, const std::vector<std::string>& files);
        ExplorerNode buildTemplateView(const std::string& filter);
        void stopTemplateWork(bool wait = true);
        // A stopped worker is joined (wait), or left to finish on its own - a parse cannot be interrupted, and typing
        // would otherwise freeze the UI behind it - and joined later, by the next stop or the destructor.
        void retireWorker(std::thread& thread, const std::shared_ptr<std::atomic<bool>>& done);
        void joinRetiredWorkers(bool onlyFinished);
        // The analyses that follow the unsaved text of the editor (WorkspaceInfo::onUnsavedChanged).
        newui::SyncReturn handleUnsavedChanged(WorkspaceInfo& sender);
        // What the Macros and Templates tabs analyze: the active file, or the files of its folder, per the scope.
        struct AnalysisTarget
        {
            bool folder = false;
            std::string path;                 // the file or folder
            std::string key;                  // changes when the analysis would
            std::vector<std::string> files;
            // The files' text where an editor holds it unsaved (same order as files; null: read the disk), and the key
            // without that part: while only it changes, the last result stays on show until the new one is in.
            std::vector<std::shared_ptr<const std::string>> texts;
            std::string baseKey;
        };
        // Whether `key` names the same analysis as `shown` apart from the unsaved text.
        static bool sameBase(const std::string& key, const std::string& shown);
        // False with `message` to show when there is nothing to analyze (yet); `what` is the tab's subject ("macros").
        bool analysisTarget(const std::string& what, AnalysisTarget& target, std::string& message);
        void showAnalysisControls();   // the sub-tab rows only while Analysis is the mode
        bool followsActiveFile() const;   // the Analysis tab shows the active file's (or its folder's) analysis
        newui::SyncReturn handleInfoToggled(newui::Button& sender);
        newui::SyncReturn handleDoubleClick(newui::View& sender, const newui::Point& pt, std::uint32_t buttons, std::uint32_t keys);

        ExplorerNode buildAnalysisTree(const std::string& filter);
        void rebuild();
        void scheduleRebuild();
        void setStatus(const std::string& text);
        // The bar under the mode switch: a fraction, or Found::kBusy for a sweep with no known end.
        void setProgress(float progress);
        void stopProgressSweep();
        void startWork();
        void stopWork();
        void applyFound(const std::shared_ptr<Found>& found);
        void collectProblems();   // which files, and the folders above them, have errors or warnings

        // Watching the root for changes on disk: a batch lands in handleDiskChanges() on the loop thread.
        void startWatching();
        newui::SyncReturn handleDiskChanges(newui::FileWatcher& sender, const newui::FileWatcher::Changes& changes);
        // Brings the views up to date: `full` re-reads everything (startWork), otherwise only the
        // `modified` files are re-parsed. Called when the batch is in and no load is running.
        void refresh(bool full, std::set<std::string> modified);
        void refreshModified(std::set<std::string> modified);
        void watchReply(const std::string& replyDir);   // so a configure done elsewhere is noticed

        // The rows open and the one selected, by name, so a rebuild of the same view can put them back.
        TreeState saveTreeState();
        void restoreTreeState(const TreeState& state, bool sameView);
        // The tree for the current mode, filter and data. Empty while it is being built on a worker (Symbols) and the
        // tree shown is already this view's: it stays until the new one is in, rather than flash a message.
        std::optional<ExplorerNode> buildTree(bool sameView);
        // The Symbols tree for `filter`: from the cache, else built on a worker (rebuild() runs when it is in; nullptr
        // meanwhile), else here when there is no run loop.
        std::shared_ptr<const ExplorerNode> symbolsTree(const std::string& filter);
        // On the Symbols worker: brings the class model up to date with `input`, and the snapshot to publish.
        static std::shared_ptr<const ClassSnapshot> updateClasses(ClassWork& work, ClassInput input, std::vector<std::string>& changedIds);
        ClassInput takeClassInput();   // what the next job applies (moved out)
        void newClassWork();           // a folder opened: a model of its own, with the folder's rule table
        void showSymbolsChips();
        newui::SyncReturn handleChip(newui::Button& sender);
        newui::SyncReturn handleTreeMouseDown(newui::View& sender, const newui::Point& pt, std::uint32_t buttons, std::uint32_t keys);
        void showContextMenu();
        void showFolderMenu(const std::string& folder);
        void showFileMenu(const std::string& file);
        void addFileEntries(newui::MenuItem& menu, const std::string& path);
        void showProductMenu();
        void showOwnershipMenu(const std::vector<std::size_t>& path);   // a field's relationship badge clicked (CL-4)
        // Member edits: what the Symbols row at `path` is (a member, a section, a class); false for anything else.
        bool memberPlaceAt(const std::vector<std::size_t>& path, MemberMenuPlace& place) const;
        void runMemberAction(MemberEditAction action);
        bool memberKey(std::uint32_t keys, std::uint32_t vk);
        // F2 and Change Type: edited over the selected row; false when that row isn't the action's.
        bool beginInline(const MemberEditAction& action, const std::string& current);
        void ensureInline();
        // Add Class from a namespace or folder row: a name field over the row (CL-3d).
        void beginAddClass(const std::vector<std::size_t>& path, const std::string& scope, const std::string& folder);
        std::string namespaceAt(const std::vector<std::size_t>& path) const;
        // Products' "+": the kind asked when there are several, then an empty row under the heading or list with a name field.
        void addAt(const ProjectAdd& where);
        void beginAdd(const ProjectAdd& where, const std::string& name);
        void editDraft(const std::string& name, const std::string& error);
        void commitDraft(const std::string& name);
        void dropDraft();
        std::optional<std::vector<std::size_t>> addRowPath(ExplorerNode::AddRow which) const;
        std::optional<newui::Rect> draftRect() const;
        newui::Rect inlineOver_;
        InlineEditField* inline_ = nullptr;   // a child of tree_, made on first use
        MemberEditRequest inlineRequest_;
        std::optional<ProjectAdd> draft_;   // what is being named (inline_ is over its row)
        void dropMember(const std::wstring& text, const newui::Point& at, bool shift);
        static constexpr const char* kMemberDragPrefix = "codetools-member:";   // drag text: prefix, class id, newline, member id
        void selectAtCaret();
        // Outside the Symbols view, a diagram still wants the snapshot current: the same job, without showing its tree.
        void refreshClassesIfWanted();
        newui::ScopedConnection wantedConnection_;
        // Opens the sections that start open (public, protected) the first time their class is opened.
        newui::SyncReturn handleTreeDataChanged(newui::TreeController& sender);
        void stopSymbolsWork();
        void dropTrees();   // the index changed: forget the trees built from it
        // The tree for view `key`: the one built before from this index, or `build()`'s (kept, unless a load is running).
        ExplorerNode cachedTree(const std::string& key, const std::function<ExplorerNode()>& build);

        newui::View* view_ = nullptr;                    // owned by the host
        newui::Label* rootName_ = nullptr;
        newui::Label* rootPath_ = nullptr;
        newui::Label* status_ = nullptr;
        newui::TextField* filter_ = nullptr;
        newui::SegmentedControl* modeControl_ = nullptr;
        newui::SegmentedControl* analysisControl_ = nullptr;
        newui::SegmentedControl* includeViewControl_ = nullptr;
        newui::SegmentedControl* macroScopeControl_ = nullptr;
        newui::View* macroScopeHost_ = nullptr;
        newui::SegmentedControl* configControl_ = nullptr;   // which configuration's object files give the code sizes
        newui::View* configHost_ = nullptr;
        std::vector<std::string> configChoices_;              // what configControl_ lists (shown when more than one)
        std::string pinnedConfiguration_;                     // the user's pick; empty: the IDE's active configuration
        newui::View* cardHost_ = nullptr;
        newui::Label* cardTitle_ = nullptr;
        newui::SegmentedControl* cardSteps_ = nullptr;
        newui::Button* cardGraph_ = nullptr;
        newui::Connection cardGraphConnection_;
        newui::TextControl* cardText_ = nullptr;
        newui::Label* cardWarning_ = nullptr;
        std::shared_ptr<const ExplorerCard> card_;
        newui::View* analysisHost_ = nullptr;
        newui::View* includeViewHost_ = nullptr;
        newui::TreeView* tree_ = nullptr;
        newui::Button* infoButton_ = nullptr;
        bool showInfo_ = false;
        ProjectStats stats_;
        newui::Progress* progress_ = nullptr;
        newui::RunLoop::TimerHandle progressTimer_ = newui::RunLoop::kInvalidTimerHandle;
        float progressPhase_ = 0.0f;
        ExplorerTreeModel* model_ = nullptr;             // owned by tree_'s controller

        std::string root_;
        ExplorerMode mode_ = ExplorerMode::Symbols;
        AnalysisTab analysisTab_ = AnalysisTab::Includes;
        IncludeView includeView_ = IncludeView::Impact;
        std::string activeFile_;
        MacroScope macroScope_ = MacroScope::ActiveFile;
        std::shared_ptr<std::vector<MacroFile>> macroResult_;   // the analysis of what macroKey_ names
        std::string macroKey_;
        std::string macroRunningKey_;
        std::shared_ptr<std::atomic<bool>> macroCancel_;
        std::thread macroThread_;
        std::shared_ptr<std::atomic<bool>> macroDone_;
        struct RetiredWorker
        {
            std::thread thread;
            std::shared_ptr<std::atomic<bool>> done;
        };
        std::vector<RetiredWorker> retired_;
        newui::Connection unsavedConnection_;
        std::shared_ptr<std::vector<TemplateFile>> templateResult_;   // the analysis of what templateKey_ names
        std::string templateKey_;
        std::string templateRunningKey_;
        std::shared_ptr<std::atomic<bool>> templateCancel_;
        std::thread templateThread_;
        std::shared_ptr<std::atomic<bool>> templateDone_;
        std::shared_ptr<const cpptools::IncludeGraph> includeGraph_;   // built when Analysis first needs it; dropped when the index changes
        OpenHandler open_;

        std::shared_ptr<cpptools::ProjectIndex> index_;
        std::shared_ptr<cmakemodel::Model> cmake_;
        std::shared_ptr<FileProblems> problems_;
        std::shared_ptr<FileProducts> products_;         // which products each file is in; read by lazily loaded folders
        std::string buildDir_;
        std::string preferredBuildDir_;                  // setBuildDir's
        std::string loadedTreeKey_;                      // the build tree the last load started from (BuildTree::key)
        std::string note_;                               // why Products is empty, when it is
        std::string status_text_;

        bool background_ = true;
        std::unique_ptr<newui::FileWatcher> watcher_;
        newui::Connection watcherConnection_;
        std::string pendingReplyDir_;          // the build's reply folder, found by the load and watched once it is done
        std::string replyDir_;                 // <build>/.cmake/api/v1, watched for a new index
        newui::FileWatcher::WatchId replyWatch_ = newui::FileWatcher::kInvalidWatch;
        std::string loadedReplyIndex_;         // the index the model in cmake_ was read from
        std::string treeViewKey_;              // which view the tree last showed (mode, filter, info)
        // Trees built from a finished index, by view: showing one again costs a copy, not a rebuild. Dropped whenever the
        // index changes.
        std::map<std::string, std::shared_ptr<const ExplorerNode>> treeCache_;
        ProjectModel* ownProject_ = nullptr;   // owned by view_
        ProjectModel* project_ = nullptr;      // what Products shows: ownProject_, or the host's
        newui::ScopedConnection projectChanged_;
        newui::ScopedConnection projectFreeing_;
        newui::ScopedConnection addPressed_;
        static constexpr long long kSaveEveryMs = 15000;   // how often a long index is written out while it runs
        unsigned treeEpoch_ = 0;              // bumped by dropTrees(), so a tree built from an older index is not kept
        std::string symbolsRunningKey_;        // the Symbols tree being built on symbolsThread_, if any
        std::shared_ptr<std::atomic<bool>> symbolsCancel_;
        std::thread symbolsThread_;
        bool loading_ = false;                 // startWork()'s job has not delivered its final result
        bool refreshFull_ = false;             // changes that came in during a load, applied when it ends
        std::set<std::string> refreshModified_;
        std::shared_ptr<Alive> alive_;
        std::thread worker_;
        newui::RunLoop::TimerHandle filterTimer_ = newui::RunLoop::kInvalidTimerHandle;
        newui::RunLoop* loop_ = nullptr;
        // The class view.
        ClassViewModel* classView_ = nullptr;   // owned by view_
        std::shared_ptr<ClassWork> classWork_;
        bool classFull_ = true;                                          // rebuild every class on the next job
        std::set<std::string> classFiles_;                               // files re-parsed since the last job
        std::map<std::string, std::shared_ptr<const std::string>> classBuffers_;   // edited buffers (null: back to the file)
        std::string typesNote_;                                          // setTypesNote()
        bool answeringNow_ = false;                                      // in classesNow()'s onClassesNow
        std::map<std::string, std::map<std::string, std::vector<classmodel::Type>>> classProvided_;   // provideTypes() since the last job
        std::map<std::string, std::shared_ptr<const std::string>> lastBuffers_;    // WorkspaceInfo's when last seen
        newui::ScopedConnection problemsConnection_;
        newui::ScopedConnection hoverConnection_;
        newui::ScopedConnection leaveConnection_;
        newui::ScopedConnection undoKeyConnection_;
        HoverTooltip* rowTooltip_ = nullptr;   // the view's: a member row's problems
        static constexpr float kTooltipOffset = 18.0f;   // below the pointer
        static constexpr float kInlineIndent = 16.0f;    // a tree level, for the in-place editor
        SymbolsOptions symbolsOptions_;
        bool followCaret_ = true;
        std::string caretPath_;
        std::size_t caretLine_ = 0;
        newui::RunLoop::TimerHandle caretTimer_ = newui::RunLoop::kInvalidTimerHandle;
        newui::RunLoop::TimerHandle bufferTimer_ = newui::RunLoop::kInvalidTimerHandle;
        static constexpr long long kBufferPauseMs = 400;   // typing pause before the class rows follow a buffer
        static constexpr std::size_t kMaxDiagramFiles = 40;   // in the Add to Diagram submenu
        static constexpr long long kCaretPauseMs = 150;
        std::set<std::vector<std::string>> defaultsOpened_;   // sections opened by default once, by names from the top
        bool openingDefaults_ = false;
        newui::View* symbolsChips_ = nullptr;
        newui::Button* chipClassesOnly_ = nullptr;
        newui::Button* chipNonPublic_ = nullptr;
        newui::Button* chipInherited_ = nullptr;
        newui::Button* chipFollowCaret_ = nullptr;
        newui::Connection modeConnection_;
        newui::Connection analysisConnection_;
        newui::Connection includeViewConnection_;
        newui::Connection macroScopeConnection_;
        newui::Connection configConnection_;
        newui::Connection cardStepConnection_;
    };
}
