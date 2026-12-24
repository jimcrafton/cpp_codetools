#pragma once

// Class edits (docs/class-view-plan.md §5.1, CL-3a): one edit the diagram or the Symbols view makes, spanning several
// files, applied to the open buffers (a file that isn't open gets a background tab; nothing is saved), and undone as
// one step. Checks run after it in the background and publish what they find as edit diagnostics.

#include "DocumentEditService.h"

#include <newui/delegate.h>
#include <newui/models.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace newui { class RunLoop; }
namespace classmodel { class CodeIndex; }
namespace cmakemodel { struct Model; }

namespace CodeToolsVsix
{
    class NativeEditor;
    struct ClassSnapshot;
    class ClassEditBackend;
    // What onMemberTextWanted asks for (ClassEditBackend::memberText).
    // CL-3d: a method's return type, and its member template head ("template <typename U>", "" for none).
    enum class MemberText { Comment, FieldType, Parameters, ReturnType, TemplateHead };
    struct MemberEditRequest;

    // One replacement in a file, in UTF-8 bytes into the text it was planned on (the planners' unit).
    struct ByteEdit
    {
        std::size_t offset = 0;
        std::size_t length = 0;   // 0: an insert
        std::string text;
    };

    struct ClassEditFile
    {
        std::wstring path;
        std::vector<ByteEdit> edits;   // into the file's text as the buffer has it now; not overlapping
        // Create (CL-3d): a new file, its text the edits applied to "" (an unsaved buffer; the first save writes it).
        // Remove: the file is deleted (its tab closes); undo writes it back.
        enum class Kind { Edit, Create, Remove };
        Kind kind = Kind::Edit;
    };


    // A file's text before and after an edit.
    struct FileChange
    {
        std::wstring path;
        std::wstring before;
        std::wstring after;
        enum class Kind { Edit, Created, Removed };   // Created: `before` is "" (no file); Removed: `after` is
        Kind kind = Kind::Edit;
        bool onDisk = true;   // Removed: it was a file (else an unsaved new buffer: undo makes the buffer again)
        std::wstring madeFolder;   // Created: the outermost folder made for it; undo removes it when it is empty again
        std::vector<std::wstring> earlier;   // Created: its texts before `after`; the file has one of them while edits are unsaved

        // A later change to the same file: this one now ends where that does.
        void extendTo(const FileChange& next);
    };

    // The "changed since" check (shared with the Claude panel's Undo this turn): whether an editor's text is still what
    // an edit left. And the restore: the editor's text back to `before` as one undoable edit, replacing only what
    // differs, so the rest of the text (and what is marked in it) stays put.
    bool unchangedSince(const NativeEditor& editor, const FileChange& change);
    bool restoreBefore(NativeEditor& editor, const FileChange& change);
    // The same for a file the edit created: whether its buffer (`open`; null when it isn't open) or the file is still as the
    // edit made it (and the file not someone else's by now), and, once its tab is closed, deleting it.
    bool createdAsLeft(const NativeEditor* open, const FileChange& change);
    void removeCreated(const FileChange& change);

    // What a check found.
    struct EditDiagnostic
    {
        std::wstring path;
        std::size_t line = 0;     // 1-based
        std::size_t column = 0;   // 1-based; 0: the line
        bool isError = true;
        std::string message;
        std::string symbolId;     // the member or class it is about ("" none)

        bool operator==(const EditDiagnostic& o) const
        {
            return path == o.path && line == o.line && column == o.column && isError == o.isError && message == o.message &&
                   symbolId == o.symbolId;
        }
    };

    // What a check reads, on the worker. Fixed when the check starts: the files' text, and the index and class model as
    // they were then (read-only views that don't change while it runs).
    struct EditCheckInput
    {
        std::string label;
        std::vector<std::string> subjects;
        // The edited files, the files the edit says its checks read and the files its last diagnostics were in, as the
        // buffers (or the disk) have them now (UTF-8).
        std::vector<std::pair<std::wstring, std::string>> files;
        std::shared_ptr<const classmodel::CodeIndex> index;   // null: no index (tests)
        std::shared_ptr<const ClassSnapshot> classes;           // null: no class model
        std::shared_ptr<const std::atomic<bool>> cancel;

        // A newer run, an undo or closing the window: stop and return anything (it is dropped). Poll it in long work.
        bool cancelled() const { return cancel && cancel->load(); }
    };
    using EditCheck = std::function<std::vector<EditDiagnostic>(const EditCheckInput&)>;

    struct ClassEdit
    {
        std::string label;                   // what it did ("Make shapeAt private"); Undo says it
        std::vector<ClassEditFile> files;
        std::vector<std::string> subjects;   // the classes and members it is about (ids): their rows get its diagnostics
        std::vector<std::string> checks;     // names of registered checks to run once it is applied
        // Checks made for this edit by its language's back end (what they need captured); run with the named ones.
        std::vector<EditCheck> ownChecks;
        std::vector<std::wstring> reads;     // files its checks read besides the edited ones (the uses of a member)
    };

    // The class edits made in one window: the undo history, and each edit's diagnostics while its checks find problems.
    class ClassEdits : public newui::Model
    {
    public:
        static constexpr std::size_t kMaxUndo = 50;
        // Past this many files that aren't open, an edit puts those files in hidden buffers instead of background tabs.
        static constexpr std::size_t kHiddenAfter = 5;
        // The pause after a change before the outstanding checks run again.
        static constexpr std::chrono::milliseconds kRecheckDelay{ 250 };
        // The check that tests use: every line holding kTestMarker is an error about the edit's first subject.
        static constexpr const char* kTestCheck = "test-marker";
        static constexpr const char* kTestMarker = "CLASS_EDIT_TEST_ERROR";
        static std::vector<EditDiagnostic> testMarkerCheck(const EditCheckInput& input);

        ClassEdits();
        ~ClassEdits() override;

        // Where the buffers are: a query for the editor showing a file (path, opened, editor), answered by whoever owns
        // the tabs; it opens a background tab when the file isn't open (and says so in `opened`). Null: it can't.
        newui::Delegate<ClassEdits, const std::wstring&, bool&, NativeEditor*&> onEditorWanted;
        // The editor showing a file if one is open; never opens one (null: read the disk).
        newui::Delegate<ClassEdits, const std::wstring&, NativeEditor*&> onOpenEditorWanted;
        // What checks read besides the files: the index and the class model now (either may stay null).
        newui::Delegate<ClassEdits, std::shared_ptr<const classmodel::CodeIndex>&, std::shared_ptr<const ClassSnapshot>&>
            onContextWanted;
        // Query (file, text, index): the index once it has read `text` for `file`, waiting briefly; left null when it
        // couldn't in time. What an edit asks before it relies on the index's extents for a file.
        newui::Delegate<ClassEdits, const std::string&, const std::string&, std::shared_ptr<const classmodel::CodeIndex>&>
            onIndexRefreshWanted;
        // Query (cmake, root): the CMake project and the folder open (either may stay empty).
        newui::Delegate<ClassEdits, std::shared_ptr<const cmakemodel::Model>&, std::string&> onProjectWanted;
        // Query (files): the project's C/C++ files the index doesn't read (a rename lists the old name found in them).
        newui::Delegate<ClassEdits, std::vector<std::string>&> onUnindexedFilesWanted;
        // Query (path, edit id, edit label, editor): a hidden buffer for a file that isn't open (CL-3c), made for the edit
        // with that id. Unanswered: the file opens as onEditorWanted says.
        newui::Delegate<ClassEdits, const std::wstring&, std::uint64_t, const std::string&, NativeEditor*&> onHiddenEditorWanted;
        // Query (path, text, editor): a new unsaved buffer named `path` holding `text`, for a file an edit creates (a
        // background tab). Null: it can't, and the edit fails.
        newui::Delegate<ClassEdits, const std::wstring&, const std::wstring&, NativeEditor*&> onNewEditorWanted;
        // An undo put back a file the edit had put in a hidden buffer, and its text is the file's again: it can go.
        newui::Delegate<ClassEdits, const std::wstring&> onHiddenDone;
        // An undo put back a file whose tab the edit had opened, and its text is the file's again: the tab can close.
        newui::Delegate<ClassEdits, const std::wstring&> onTabDone;
        // Query (path, edit label, reload): a hidden buffer's file changed on disk and the buffer was edited since the
        // edit: reload the edit's files that change on disk (their unsaved text is lost)? Asked once per edit; unanswered
        // (not Handled): kept this time, asked again next time.
        newui::Delegate<ClassEdits, const std::wstring&, const std::string&, bool&> onReloadAsked;

        // Checks run on a worker and post their results to `loop`; without one they run before apply() returns.
        void setRunLoop(newui::RunLoop* loop);

        // Applies the edit to the open buffers, opening a background tab for a file that isn't open. Every file is checked
        // before any changes: false, `error` says why, and nothing changed when one can't be applied.
        bool apply(const ClassEdit& edit, std::string& error);

        bool canUndo() const { return !history_.empty(); }
        std::uint64_t lastEditId() const { return history_.empty() ? 0 : history_.back().id; }
        bool hasEdit(std::uint64_t id) const;   // still in the undo history
        std::vector<std::wstring> filesOf(std::uint64_t id) const;   // the files that edit changed
        // The newest edit that changed `path` and whether the buffer still holds what it left there (nobody has typed in
        // it since): false when no edit in the history changed it.
        bool lastEditOf(const std::wstring& path, std::uint64_t& id, std::string& label, bool& untouched);
        // The file's buffer was reloaded from disk: the edits no longer hold anything in it, and their undo leaves it be.
        void dropFile(const std::wstring& path);
        // A hidden buffer's file changed on disk: whether to load it. Yes when no edit holds anything in it, or the buffer
        // is untouched since the edit; else onReloadAsked, once per edit. On yes the edits drop the file, and
        // `reloadedFrom` is the label of the edit that no longer changes it ("" when none did).
        bool reloadHidden(const std::wstring& path, std::string& reloadedFrom);
        std::string undoLabel() const { return history_.empty() ? std::string() : history_.back().label; }
        // Undoes the last class edit in every file it touched (a tab it opened, and nobody saved since, closes again). A
        // file already back to its text before the edit (undone in its own editor) counts as undone. A file changed in any
        // other way refuses the whole undo: false, nothing changes, and `error` names the files.
        bool undo(std::string& error);

        // A file's text as an edit would see it: the open buffer's, else the disk's (UTF-8; "" when neither).
        std::string textOf(const std::wstring& path);

        // The member edits' back ends, one per language (docs/class-view-plan.md §7). The views ask for an edit by ids;
        // the back end for the class's language plans it (with the classes from onContextWanted and the buffers), and
        // it is applied. False and `error` when it can't be planned or applied.
        void addBackend(std::unique_ptr<ClassEditBackend> backend);
        const ClassEditBackend* backendFor(const std::string& language) const;
        bool request(const MemberEditRequest& request, std::string& error);
        // The comment above a member, from its class's back end ("" for none).
        std::string memberText(const std::string& classId, const std::string& memberId, MemberText what);

        // Checks by name (registered once; they run on the worker).
        void addCheck(const std::string& name, EditCheck check);
        // Every applied edit's latest diagnostics, oldest edit first. An edit's stay until its checks come back empty or it
        // is undone.
        const std::vector<EditDiagnostic>& diagnostics() const { return diagnostics_; }
        std::uint64_t diagnosticsRun() const { return run_; }   // changes whenever diagnostics() does
        // Something an outstanding check reads may have changed (a buffer, a file on disk, the index): after a pause,
        // each edit with diagnostics runs its checks again if what they read differs from their last run.
        void recheck();

        // Each applied edit, and each undo, file by file: for the MCP edit observer.
        newui::Delegate<ClassEdits, const std::vector<FileChange>&> onApplied;

        // CL-5: several edits as one. Between beginGroup and endGroup each edit is applied as usual (the next one plans on
        // its result) but nothing is reported; endGroup makes them one undo step called `label`, its checks the edits'
        // together, and reports it once (onApplied); cancelGroup takes them all back unreported. Returns the step's id
        // (0: the group made no edit).
        void beginGroup();
        std::uint64_t endGroup(const std::string& label);
        void cancelGroup();
        bool grouping() const { return grouping_; }
        // A script's run (PY-2) is one undo step, made up as it goes so nothing is held open meanwhile. Each edit joins the
        // run's step when that is the newest one and still holds in the files both change; else (the user or Claude edited in
        // between) it starts another, so an undo never takes back what someone else typed. Both return the step's id (0: the
        // edits cancel out). record: an edit already made outside ClassEdits. joinRun: the newest class edit is the run's.
        std::uint64_t record(const FileChange& change, std::uint64_t run, const std::string& label);
        std::uint64_t joinRun(std::uint64_t run, const std::string& label);
        // The files an edit changed so far as (path, text now), and whether its checks are still running; its diagnostics.
        std::vector<std::pair<std::wstring, std::wstring>> changesOf(std::uint64_t id) const;
        bool checking(std::uint64_t id) const;
        std::vector<EditDiagnostic> diagnosticsOf(std::uint64_t id) const;

    protected:
        void beforeDestruction() override;

    private:
        struct Entry
        {
            std::uint64_t id = 0;
            std::uint64_t run = 0;   // the script run it belongs to; 0 none
            std::string label;
            std::vector<FileChange> changes;
            std::vector<std::wstring> opened;   // the files it opened a tab for
            std::vector<std::wstring> hidden;   // the files it put in hidden buffers
        };
        // An applied edit whose checks are running or found something.
        struct Watched
        {
            std::uint64_t id = 0;   // its Entry's
            std::string label;
            std::vector<std::string> subjects;
            std::vector<EditCheck> checks;
            std::vector<std::wstring> files;   // the files it edited, then the other files its checks read
            std::vector<EditDiagnostic> found;
            std::uint64_t job = 0;             // the run whose results are wanted
            // What that run read: a recheck with the same inputs is skipped.
            std::vector<std::pair<std::wstring, std::string>> read;
            std::shared_ptr<const classmodel::CodeIndex> index;
            std::shared_ptr<const ClassSnapshot> classes;
            bool delivered = false;            // the wanted run came back
        };
        struct Job
        {
            std::uint64_t entry = 0;
            std::uint64_t id = 0;
            std::vector<EditCheck> checks;
            EditCheckInput input;
            std::shared_ptr<std::atomic<bool>> cancel;
        };

        NativeEditor* editorFor(const std::wstring& path, bool& opened);
        Watched* watched(std::uint64_t entry);
        void mergeFrom(std::size_t first, const std::string& label);   // history_[first..] as one entry, checks together
        void queueChecks(Watched& edit, bool first);   // first: ahead of the queue (a new edit)
        void cancelJobs(std::uint64_t entry);
        void requeueRunning();
        void runRecheck();
        void deliver(std::uint64_t entry, std::uint64_t job, std::vector<EditDiagnostic> found);
        void publish();
        void workerLoop(newui::RunLoop* loop);
        static std::vector<EditDiagnostic> runChecks(const Job& job);

        newui::RunLoop* loop_ = nullptr;
        std::vector<Entry> history_;
        std::map<std::uint64_t, bool> reloadAnswers_;   // onReloadAsked's answer, by edit id
        std::uint64_t nextEntry_ = 0;
        std::map<std::string, EditCheck> checks_;
        std::map<std::string, std::unique_ptr<ClassEditBackend>> backends_;   // by language
        std::vector<Watched> watched_;   // oldest first
        std::vector<EditDiagnostic> diagnostics_;
        std::uint64_t run_ = 0;
        std::uint64_t nextJob_ = 0;
        std::uintptr_t recheckTimer_ = 0;   // a postDelayed handle; 0 none
        bool grouping_ = false;
        std::uint64_t groupFirst_ = 0;      // the first entry id the group may hold

        // The worker: one thread for the window's life, taking jobs in order.
        std::thread worker_;
        std::mutex mutex_;
        std::condition_variable wake_;
        std::deque<Job> queue_;                          // under mutex_
        std::uint64_t runningEntry_ = 0;                 // under mutex_; 0 none
        std::shared_ptr<std::atomic<bool>> runningCancel_;   // under mutex_
        bool stopping_ = false;                          // under mutex_
    };
}
