#pragma once

#include "../IdeContext.h"
#include "../WorkerThread.h"
#include "ConflictBar.h"

#include <git/conflicts.h>

#include <newui/controllers.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace newui
{
    class RunLoop;
}

namespace CodeToolsVsix
{
    class CppEditor;
}

namespace codetools
{
    class BuildController;
    class GitController;
    class GitDiffController;

    // Merge conflicts in the open editors: the two sides tinted, Keep Mine / Theirs / Both and Compare on each, a bar above the
    // text (ConflictBar), one entry each in Problems, and staging the file when none is left. Only for files git says are in
    // conflict. The markers are looked for on a thread. Base: newui::Controller. Owner: the root view (createOwned).
    class ConflictController : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kPoll{ 200 };

        void bind(IdeContext& context, GitController& git, GitDiffController& diffs, BuildController& build);
        void start();
        void shutdown();

        // The file as text, at its first conflict. `relative`: as git names it.
        void open(const std::string& relative);

        // What a side is called in the text, and on its button.
        struct Names
        {
            std::string mine;
            std::string theirs;
            std::string shortMine;   // "Mine"; in a rebase "First"
            std::string shortTheirs;
            std::string keepMine;
            std::string keepTheirs;
        };
        // The labels: what git wrote on the marker lines, for a side whose name isn't known.
        Names names(const std::wstring& mineLabel, const std::wstring& theirsLabel) const;
        std::vector<std::string> unsettled() const;   // files, as git names them
        std::string activeFile() const;               // the active editor's, with conflicts in its text; empty: none

    protected:
        void beforeDestruction() override;

    private:
        struct Tracked
        {
            std::string path;                 // as its tab has it
            std::string relative;
            ConflictBar* bar = nullptr;       // in the editor's views: used only while the tab is there
            bool scanned = false;
            bool scanning = false;
            std::uint64_t version = 0;        // the text looked through last
            std::vector<git::Conflict> conflicts;
            std::size_t most = 0;             // that there were at once
            std::size_t shownAt = 0;          // the one the bar counts from
            bool twice = false;               // both sides of one were kept that are alike
            bool goToFirst = false;
            bool staged = false;              // from here
            bool staging = false;             // so, but git's status isn't read again yet
            std::vector<newui::ScopedConnection> connections;
        };

        void addCommands();
        void poll();
        void begin(CodeToolsVsix::CppEditor& editor, const std::string& path, const std::string& relative);
        void end(CodeToolsVsix::CppEditor* editor, Tracked& tracked, bool open);
        void scan(CodeToolsVsix::CppEditor& editor, Tracked& tracked);
        void showMarks(CodeToolsVsix::CppEditor& editor, Tracked& tracked);
        void showBar(CodeToolsVsix::CppEditor& editor, Tracked& tracked);
        // The editor, if its tab is still there.
        Tracked* trackedAt(CodeToolsVsix::CppEditor* editor, const std::string& path);
        CodeToolsVsix::CppEditor* active() const;
        // The active editor's, with its text looked through as it is now; null: no conflicts there.
        Tracked* current() const;

        void act(CodeToolsVsix::CppEditor* editor, const std::string& path, ConflictBar::Action action);
        void linkClicked(CodeToolsVsix::CppEditor* editor, const std::string& path, std::size_t conflict, std::size_t label);
        // The conflict the caret is in or before; the last one when it is after them all.
        std::size_t atCaret(const CodeToolsVsix::CppEditor& editor, const Tracked& tracked) const;
        void keep(CodeToolsVsix::CppEditor& editor, Tracked& tracked, const std::vector<std::size_t>& which, git::Keep what);
        void keepAll(git::Keep what);
        void compare(CodeToolsVsix::CppEditor& editor, const Tracked& tracked, std::size_t conflict);
        void chosen(const std::string& relative, const std::wstring& mine, const std::wstring& theirs, std::size_t choice);
        void step(int direction);
        void goTo(CodeToolsVsix::CppEditor& editor, const git::Conflict& conflict);
        void showMenu();
        void primary(CodeToolsVsix::CppEditor& editor, Tracked& tracked);
        std::string withoutMarkers(const std::string& relative) const;

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
        GitDiffController* diffs_ = nullptr;
        BuildController* build_ = nullptr;
        newui::RunLoop* loop_ = nullptr;
        std::map<CodeToolsVsix::CppEditor*, Tracked> tracked_;
        std::map<std::string, std::string> relatives_;   // by path: asking the disk each time takes long
        std::string opening_;                            // open()'s file, until its editor is there
        git::MergeState shown_;                          // whose names the marks have
        WorkerThread worker_;
    };
}
