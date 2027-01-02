#include "DebugController.h"

#include "dbg/session.h"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <system_error>

namespace CodeToolsVsix
{
    namespace
    {
        bool samePath(const std::filesystem::path& a, const std::filesystem::path& b)
        {
            std::error_code ec;
            if (std::filesystem::equivalent(a, b, ec) && !ec)
            {
                return true;
            }
            return a.lexically_normal().generic_wstring() == b.lexically_normal().generic_wstring();
        }
    }

    DebugController::DebugController() : DebugController(std::make_unique<dbg::DebugSession>())
    {
    }

    DebugController::DebugController(std::unique_ptr<dbg::IDebugSession> session) : session_(std::make_unique<dbg::SwitchSession>(std::move(session)))
    {
    }

    const char* DebugController::stateName(dbg::SessionState state)
    {
        switch (state)
        {
        case dbg::SessionState::Idle: return "Not debugging";
        case dbg::SessionState::Launching: return "Launching...";
        case dbg::SessionState::Running: return "Running";
        case dbg::SessionState::Paused: return "Paused";
        case dbg::SessionState::Exited: return "Exited";
        }
        return "";
    }

    dbg::Result DebugController::start(const std::filesystem::path& exe, const std::string& args)
    {
        dbg::LaunchOptions options;
        options.exe = exe;
        options.args = args;
        return start(options);
    }

    dbg::Result DebugController::start(const dbg::LaunchOptions& options)
    {
        return startWith(options, [this](const dbg::LaunchOptions& all) { return session_->launch(all); });
    }

    dbg::Result DebugController::startOn(std::unique_ptr<dbg::IDebugSession> debugger, const dbg::LaunchOptions& options)
    {
        return startWith(options, [this, &debugger](const dbg::LaunchOptions& all) { return session_->launchOn(std::move(debugger), all); });
    }

    template <typename Launch>
    dbg::Result DebugController::startWith(dbg::LaunchOptions options, Launch launch)
    {
        if (options.cwd.empty())
        {
            options.cwd = options.exe.parent_path();
        }
        runPastInitialBreak_ = true;
        const dbg::Result result = launch(options);
        if (!result.ok)
        {
            runPastInitialBreak_ = false;
        }
        return result;
    }

    dbg::Result DebugController::attach(std::uint32_t pid, const paths::SymbolPath& symbolPath)
    {
        return session_->attach(pid, symbolPath);
    }

    dbg::Result DebugController::openDump(const paths::CheckedPath& dump, const paths::SymbolPath& symbolPath)
    {
        return session_->openDump(dump, symbolPath);
    }

    dbg::Result DebugController::detach()
    {
        return session_->detach();
    }

    std::vector<DebugController::ProcessEntry> DebugController::listProcesses(const std::string& filter)
    {
        std::vector<ProcessEntry> result;
        auto lower = [](std::string s)
        {
            for (char& c : s)
            {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return s;
        };
        const std::string needle = lower(filter);

        HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
        {
            return result;
        }
        PROCESSENTRY32W entry = {};
        entry.dwSize = sizeof entry;
        for (BOOL ok = ::Process32FirstW(snap, &entry); ok; ok = ::Process32NextW(snap, &entry))
        {
            if (entry.th32ProcessID == 0)
            {
                continue;
            }
            const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, entry.szExeFile, -1, nullptr, 0, nullptr, nullptr);
            std::string name(bytes > 0 ? bytes - 1 : 0, '\0');
            if (bytes > 1)
            {
                ::WideCharToMultiByte(CP_UTF8, 0, entry.szExeFile, -1, name.data(), bytes, nullptr, nullptr);
            }
            if (needle.empty() || lower(name).find(needle) != std::string::npos)
            {
                result.push_back({entry.th32ProcessID, name});
            }
        }
        ::CloseHandle(snap);
        std::sort(result.begin(), result.end(), [&](const ProcessEntry& a, const ProcessEntry& b)
        {
            const std::string la = lower(a.name);
            const std::string lb = lower(b.name);
            return la != lb ? la < lb : a.pid < b.pid;
        });
        return result;
    }

    void DebugController::stop()
    {
        session_->terminate();
    }

    bool DebugController::active() const
    {
        const dbg::SessionState state = session_->snapshot().state;
        return state != dbg::SessionState::Idle && state != dbg::SessionState::Exited;
    }

    std::uint32_t DebugController::shownLine(const dbg::BreakpointInfo& bp)
    {
        // Matched by name alone it is another file's line: the one asked for stays.
        const bool here = !bp.pending && bp.note.empty() && bp.bound.line != 0;
        return here ? bp.bound.line : bp.requested.line;
    }

    // The breakpoint whose mark is on the line; else one asked for there that moved away.
    const dbg::BreakpointInfo* DebugController::breakpointAt(const dbg::Snapshot& snapshot, const std::filesystem::path& file,
                                                             std::uint32_t line) const
    {
        const dbg::BreakpointInfo* moved = nullptr;
        for (const dbg::BreakpointInfo& bp : snapshot.breakpoints)
        {
            if (bp.kind != dbg::BreakpointKind::Source || (shownLine(bp) != line && bp.requested.line != line) || !samePath(bp.requested.file, file))
            {
                continue;
            }
            if (shownLine(bp) == line)
            {
                return &bp;
            }
            moved = &bp;
        }
        return moved;
    }

    dbg::Result DebugController::toggleBreakpoint(const std::filesystem::path& file, std::uint32_t line)
    {
        const dbg::Snapshot snapshot = session_->snapshot();
        if (const dbg::BreakpointInfo* bp = breakpointAt(snapshot, file, line))
        {
            return session_->removeBreakpoint(bp->id);
        }
        return session_->addBreakpoint(file, line);
    }

    bool DebugController::toggleBreakpointEnabled(const std::filesystem::path& file, std::uint32_t line)
    {
        const dbg::Snapshot snapshot = session_->snapshot();
        const dbg::BreakpointInfo* bp = breakpointAt(snapshot, file, line);
        return bp != nullptr && session_->setBreakpointEnabled(bp->id, !bp->enabled).ok;
    }

    std::vector<DebugController::Mark> DebugController::breakpointMarks(const std::filesystem::path& file) const
    {
        std::vector<Mark> marks;
        for (const dbg::BreakpointInfo& bp : session_->snapshot().breakpoints)
        {
            if (bp.kind == dbg::BreakpointKind::Source && samePath(bp.requested.file, file))
            {
                marks.push_back({ shownLine(bp), bp.enabled });
            }
        }
        return marks;
    }

    std::vector<std::uint32_t> DebugController::breakpointLines(const std::filesystem::path& file) const
    {
        std::vector<std::uint32_t> lines;
        for (const Mark& mark : breakpointMarks(file))
        {
            lines.push_back(mark.line);
        }
        return lines;
    }

    std::string DebugController::selectedLanguage() const
    {
        for (const dbg::StackFrame& frame : last_.stack)
        {
            if (frame.index == selectedFrame_)
            {
                return frame.language;
            }
        }
        return {};
    }

    std::string DebugController::describe(const dbg::Snapshot& snapshot, const std::vector<dbg::Variable>& locals)
    {
        std::string text = stateName(snapshot.state);
        if (snapshot.state == dbg::SessionState::Paused && !snapshot.stop.text.empty())
        {
            text += ": " + snapshot.stop.text;
        }
        if (snapshot.exitCode)
        {
            text += " (exit code " + std::to_string(*snapshot.exitCode) + ")";
        }
        if (!snapshot.error.empty())
        {
            text += "\n" + snapshot.error;
        }
        text += "\n";
        if (!snapshot.stack.empty())
        {
            text += "\nCall stack\n";
            for (const dbg::StackFrame& frame : snapshot.stack)
            {
                text += (frame.index == 0 ? "=> " : "   ") + frame.module + "!" + frame.function;
                if (frame.where.line > 0)
                {
                    text += "  " + frame.where.file.filename().string() + ":" + std::to_string(frame.where.line);
                }
                text += "\n";
            }
        }
        if (!locals.empty())
        {
            text += "\nLocals\n";
            for (const dbg::Variable& v : locals)
            {
                text += "   " + v.name + " = " + v.value + "   (" + v.type + ")\n";
            }
        }
        return text;
    }

    std::string DebugController::keyOf(bool watch, const std::vector<std::size_t>& path) const
    {
        std::string key = watch ? "W" : "L";
        const std::vector<VarNode>* level = watch ? &watchNodes_ : &locals_;
        for (std::size_t index : path)
        {
            if (index >= level->size())
            {
                break;
            }
            key += "/" + (*level)[index].var.name;
            level = &(*level)[index].children;
        }
        return key;
    }

    DebugController::VarNode* DebugController::mutableNode(bool watch, const std::vector<std::size_t>& path)
    {
        std::vector<VarNode>* level = &roots(watch);
        VarNode* node = nullptr;
        for (std::size_t index : path)
        {
            if (index >= level->size())
            {
                return nullptr;
            }
            node = &(*level)[index];
            level = &node->children;
        }
        return node;
    }

    const DebugController::VarNode* DebugController::nodeAt(bool watch, const std::vector<std::size_t>& path) const
    {
        return const_cast<DebugController*>(this)->mutableNode(watch, path);
    }

    bool DebugController::loadChildren(VarNode& node)
    {
        if (node.loaded)
        {
            return !node.children.empty();
        }
        std::vector<dbg::Variable> kids;
        if (!session_->children(node.var.expression, kids).ok)
        {
            return false;
        }
        node.children.clear();
        for (dbg::Variable& kid : kids)
        {
            VarNode child;
            child.var = std::move(kid);
            node.children.push_back(std::move(child));
        }
        node.loaded = true;
        return !node.children.empty();
    }

    bool DebugController::expand(bool watch, const std::vector<std::size_t>& path)
    {
        VarNode* node = mutableNode(watch, path);
        if (node == nullptr || !node->var.hasChildren || state() != dbg::SessionState::Paused)
        {
            return false;
        }
        if (!loadChildren(*node))
        {
            return false;
        }
        expanded_.insert(keyOf(watch, path));
        return true;
    }

    void DebugController::collapse(bool watch, const std::vector<std::size_t>& path)
    {
        expanded_.erase(keyOf(watch, path));
    }

    void DebugController::restoreExpansion(std::vector<VarNode>& nodes, const std::string& prefix, bool watch)
    {
        for (VarNode& node : nodes)
        {
            const std::string key = prefix + "/" + node.var.name;
            if (node.var.hasChildren && expanded_.count(key) != 0 && loadChildren(node))
            {
                restoreExpansion(node.children, key, watch);
            }
        }
    }

    namespace
    {
        void markChanged(std::vector<DebugController::VarNode>& nodes, const std::string& prefix,
                         const std::map<std::string, std::string>& previous)
        {
            for (DebugController::VarNode& node : nodes)
            {
                const std::string key = prefix + "/" + node.var.name;
                auto it = previous.find(key);
                node.changed = it != previous.end() && it->second != node.var.value;
                markChanged(node.children, key, previous);
            }
        }

        void collectValues(const std::vector<DebugController::VarNode>& nodes, const std::string& prefix,
                           std::map<std::string, std::string>& out)
        {
            for (const DebugController::VarNode& node : nodes)
            {
                const std::string key = prefix + "/" + node.var.name;
                out[key] = node.var.value;
                collectValues(node.children, key, out);
            }
        }
    }

    // compare: tint values that differ from the last stop (only meaningful for a fresh stop, frame 0).
    void DebugController::reloadInspection(bool compare)
    {
        locals_.clear();
        watchNodes_.clear();
        const bool paused = session_->snapshot().state == dbg::SessionState::Paused;

        if (paused)
        {
            std::vector<dbg::Variable> vars;
            session_->locals(vars);
            for (dbg::Variable& v : vars)
            {
                VarNode node;
                node.var = std::move(v);
                locals_.push_back(std::move(node));
            }
        }
        for (const std::string& expression : watchExprs_)
        {
            VarNode node;
            node.var.name = expression;
            node.var.expression = expression;
            if (paused)
            {
                const dbg::EvalResult result = session_->evaluate(expression);
                if (result.ok)
                {
                    node.var.value = result.value;
                    node.var.type = result.type;
                    std::vector<dbg::Variable> probe;
                    node.var.hasChildren = session_->children(expression, probe, 1).ok && !probe.empty();
                }
                else
                {
                    node.error = result.error.empty() ? "cannot evaluate" : result.error;
                }
            }
            watchNodes_.push_back(std::move(node));
        }

        restoreExpansion(locals_, "L", false);
        restoreExpansion(watchNodes_, "W", true);
        if (compare)
        {
            markChanged(locals_, "L", previous_);
            markChanged(watchNodes_, "W", previous_);
        }
        if (paused)
        {
            previous_.clear();
            collectValues(locals_, "L", previous_);
            collectValues(watchNodes_, "W", previous_);
        }
    }

    dbg::Result DebugController::selectFrame(std::uint32_t index)
    {
        if (state() != dbg::SessionState::Paused)
        {
            return dbg::Result::fail("not paused");
        }
        const dbg::Result result = session_->selectFrame(index);
        if (!result.ok)
        {
            return result;
        }
        selectedFrame_ = index;
        reloadInspection(false);
        report(session_->snapshot());
        return result;
    }

    void DebugController::addWatch(const std::string& expression)
    {
        if (expression.empty())
        {
            return;
        }
        watchExprs_.push_back(expression);
        reloadInspection(false);
        report(session_->snapshot());
    }

    void DebugController::setWatch(std::size_t index, const std::string& expression)
    {
        if (index >= watchExprs_.size())
        {
            return;
        }
        if (expression.empty())
        {
            removeWatch(index);
            return;
        }
        watchExprs_[index] = expression;
        reloadInspection(false);
        report(session_->snapshot());
    }

    void DebugController::removeWatch(std::size_t index)
    {
        if (index >= watchExprs_.size())
        {
            return;
        }
        watchExprs_.erase(watchExprs_.begin() + static_cast<std::ptrdiff_t>(index));
        reloadInspection(false);
        report(session_->snapshot());
    }

    void DebugController::report(const dbg::Snapshot& snapshot, bool newStop)
    {
        std::vector<dbg::Variable> flat;
        for (const VarNode& node : locals_)
        {
            flat.push_back(node.var);
        }

        Report out;
        out.version = snapshot.version;
        out.state = snapshot.state;
        out.newStop = newStop;
        out.stop = snapshot.stop;
        out.processId = session_->isHome() ? snapshot.processId : std::nullopt;
        out.text = describe(snapshot, flat);
        out.stack = snapshot.stack;
        out.breakpoints = snapshot.breakpoints;
        out.selectedFrame = selectedFrame_;
        if (snapshot.state == dbg::SessionState::Paused)
        {
            out.current = snapshot.current;
            out.selected = snapshot.current;
            for (const dbg::StackFrame& frame : snapshot.stack)
            {
                if (frame.index == selectedFrame_)
                {
                    out.selected = frame.where;
                }
            }
        }
        if (changed_)
        {
            changed_(out);
        }
    }

    void DebugController::poll()
    {
        const dbg::Snapshot snapshot = session_->snapshot();
        if (snapshot.version == reportedVersion_)
        {
            return;
        }
        reportedVersion_ = snapshot.version;

        // A launch stops first in the loader (ntdll, no source); run on to the first breakpoint or the exit, as VS does.
        if (runPastInitialBreak_ && snapshot.state == dbg::SessionState::Paused && snapshot.stop.kind == dbg::StopKind::InitialBreak)
        {
            runPastInitialBreak_ = false;
            session_->resume();
            return;
        }
        if (snapshot.state == dbg::SessionState::Exited)
        {
            runPastInitialBreak_ = false;   // it never got there: not for the next attach
        }

        // A snapshot bump at the same stop (a breakpoint list change) keeps the frame the user picked.
        const bool newStop = snapshot.state != last_.state || snapshot.stops != last_.stops || snapshot.stack.empty() != last_.stack.empty() ||
            (!snapshot.stack.empty() && !last_.stack.empty() && snapshot.stack.front().ip != last_.stack.front().ip);
        last_ = snapshot;
        if (snapshot.state != dbg::SessionState::Paused)
        {
            if (snapshot.state != dbg::SessionState::Running)
            {
                previous_.clear();   // a running target keeps it, so the next stop still compares
            }
            selectedFrame_ = 0;
            reloadInspection(false);
        }
        else if (newStop)
        {
            selectedFrame_ = snapshot.selectedFrame;   // the session's scope is there already
            reloadInspection(true);
        }
        report(snapshot, newStop && snapshot.state == dbg::SessionState::Paused);
    }
}
