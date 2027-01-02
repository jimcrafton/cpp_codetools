#pragma once

#include "dbg/isession.h"
#include "dbg/switchsession.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // Drives a debug session from the UI thread. The session has its own threads; this class only
    // polls its snapshot (poll(), from a timer) and reports a change once per snapshot version.
    // No newui types here, so it is testable without a window.
    class DebugController
    {
    public:
        // What the panel shows: state line, call stack and the top frame's locals.
        struct Report
        {
            std::uint64_t version = 0;
            dbg::SessionState state = dbg::SessionState::Idle;
            std::string text;
            dbg::SourceLocation current;   // where it stopped (the top frame; at a bob trap the line that failed); line 0 when it has not
            // For the panels: the stack and breakpoints at this version, and the frame whose locals/watches are shown.
            std::vector<dbg::StackFrame> stack;
            std::vector<dbg::BreakpointInfo> breakpoints;
            std::uint32_t selectedFrame = 0;
            bool newStop = false;          // it has just stopped, at `current`
            dbg::StopInfo stop;
            std::optional<std::uint32_t> processId;   // as the snapshot's, but never one of another computer
            dbg::SourceLocation selected;  // the selected frame's source line (== current for frame 0)
        };
        using ChangedHandler = std::function<void(const Report&)>;

        DebugController();   // over Windows' debugger, dbg::DebugSession
        explicit DebugController(std::unique_ptr<dbg::IDebugSession> session);

        void setChangedHandler(ChangedHandler handler) { changed_ = std::move(handler); }

        dbg::Result start(const std::filesystem::path& exe, const std::string& args = {});
        // Full form: an empty cwd means the exe's folder.
        dbg::Result start(const dbg::LaunchOptions& options);
        // With another debugger, for a program that isn't on this computer: until the next start(), attach() or openDump().
        dbg::Result startOn(std::unique_ptr<dbg::IDebugSession> debugger, const dbg::LaunchOptions& options);
        // Breakpoints that wait at home meanwhile (dbg::SwitchSession).
        std::size_t breakpointsHeldBack() const { return session_->heldBack(); }
        // Attach to a running process (symbolPath: folders with its symbols; defaults to nothing extra).
        dbg::Result attach(std::uint32_t pid, const paths::SymbolPath& symbolPath = {});
        // Open a crash dump for inspection only.
        dbg::Result openDump(const paths::CheckedPath& dump, const paths::SymbolPath& symbolPath = {});
        // Lets an attached/launched target keep running.
        dbg::Result detach();
        void stop();
        bool active() const;

        struct ProcessEntry
        {
            std::uint32_t pid = 0;
            std::string name;
        };
        // Running processes (Toolhelp snapshot), sorted by name then pid; `filter` is a case-insensitive substring.
        static std::vector<ProcessEntry> listProcesses(const std::string& filter = {});
        dbg::SessionState state() const { return session_->snapshot().state; }

        // A launch on its way past the loader's first stop, which poll() doesn't show.
        bool passingInitialBreak() const { return runPastInitialBreak_; }

        dbg::Result resume() { return session_->resume(); }
        dbg::Result stepOver() { return session_->stepOver(); }
        dbg::Result stepInto() { return session_->stepInto(); }
        dbg::Result stepOut() { return session_->stepOut(); }
        dbg::Result pause() { return session_->breakNow(); }

        // Adds a breakpoint on file:line, or removes the one already there. Breakpoints set while idle apply at launch.
        dbg::Result toggleBreakpoint(const std::filesystem::path& file, std::uint32_t line);
        // The breakpoints of `file` as its margin shows them: on the line asked for, or once a module has it on the line
        // with code it moved to.
        struct Mark
        {
            std::uint32_t line = 0;
            bool enabled = true;
        };
        std::vector<Mark> breakpointMarks(const std::filesystem::path& file) const;
        std::vector<std::uint32_t> breakpointLines(const std::filesystem::path& file) const;
        static std::uint32_t shownLine(const dbg::BreakpointInfo& bp);

        void removeBreakpoint(std::uint32_t id) { session_->removeBreakpoint(id); }
        void setBreakpointEnabled(std::uint32_t id, bool enabled) { session_->setBreakpointEnabled(id, enabled); }
        // Turns the breakpoint on that line off, or on again. False when there is none.
        bool toggleBreakpointEnabled(const std::filesystem::path& file, std::uint32_t line);

        void setExceptionPolicy(const dbg::ExceptionPolicy& policy) { session_->setExceptionPolicy(policy); }

        // ---- Locals / Watch tree (the selected frame; refreshed at every stop) ----
        // One row of the Locals or Watch tree. Children load lazily on expand().
        struct VarNode
        {
            dbg::Variable var;
            std::string error;             // a watch that failed to evaluate; value is empty
            bool changed = false;          // value differs from the previous stop (same frame only)
            bool loaded = false;           // children fetched
            std::vector<VarNode> children;
        };
        const std::vector<VarNode>& locals() const { return locals_; }
        const std::vector<VarNode>& watchNodes() const { return watchNodes_; }
        // Path = child indices from the roots down. `watch` picks the Watch tree instead of Locals.
        const VarNode* nodeAt(bool watch, const std::vector<std::size_t>& path) const;
        // Loads that node's children (once) and remembers it open across steps. False if it has none / not paused.
        bool expand(bool watch, const std::vector<std::size_t>& path);
        void collapse(bool watch, const std::vector<std::size_t>& path);

        // Frame whose locals and watches are shown; selectFrame() re-reads them and reports again.
        std::uint32_t selectedFrame() const { return selectedFrame_; }
        dbg::Result selectFrame(std::uint32_t index);

        // Watch expressions, evaluated in the selected frame at every stop and kept while not paused.
        void addWatch(const std::string& expression);
        void setWatch(std::size_t index, const std::string& expression);
        void removeWatch(std::size_t index);
        const std::vector<std::string>& watchExpressions() const { return watchExprs_; }

        // Call from a timer: reports the newest snapshot if its version changed since the last call.
        void poll();

        dbg::IDebugSession& session() { return *session_; }

        // The panel text for a snapshot - exposed for tests.
        // "Paused", "Running", ... for a status line.
        static const char* stateName(dbg::SessionState state);

        static std::string describe(const dbg::Snapshot& snapshot, const std::vector<dbg::Variable>& locals);

        // The selected frame's language ("bob", "cpp", ""): what Watch says about expressions depends on it.
        std::string selectedLanguage() const;

    private:
        template <typename Launch>
        dbg::Result startWith(dbg::LaunchOptions options, Launch launch);
        const dbg::BreakpointInfo* breakpointAt(const dbg::Snapshot& snapshot, const std::filesystem::path& file, std::uint32_t line) const;
        void reloadInspection(bool sameFrame);
        void report(const dbg::Snapshot& snapshot, bool newStop = false);
        bool loadChildren(VarNode& node);
        void restoreExpansion(std::vector<VarNode>& nodes, const std::string& prefix, bool watch);
        std::vector<VarNode>& roots(bool watch) { return watch ? watchNodes_ : locals_; }
        VarNode* mutableNode(bool watch, const std::vector<std::size_t>& path);
        std::string keyOf(bool watch, const std::vector<std::size_t>& path) const;

        std::vector<VarNode> locals_;
        std::vector<VarNode> watchNodes_;
        std::vector<std::string> watchExprs_;
        std::set<std::string> expanded_;               // keys of open nodes, kept across steps
        std::map<std::string, std::string> previous_;  // key -> value at the last stop, for the changed tint
        std::uint32_t selectedFrame_ = 0;
        dbg::Snapshot last_;
        std::unique_ptr<dbg::SwitchSession> session_;   // never null
        ChangedHandler changed_;
        std::uint64_t reportedVersion_ = 0;
        bool runPastInitialBreak_ = false;   // set by a launch; poll() resumes once past the loader's first stop
    };
}
