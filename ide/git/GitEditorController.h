#pragma once

#include "../IdeContext.h"
#include "../WorkerThread.h"
#include "ChangePeek.h"

#include <git/changes.h>
#include <git/status.h>

#include <newui/controllers.h>
#include <newui/delegate.h>
#include <newui/geometry.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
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
    class GitController;

    // git in the open editors: bars in the margin for the lines that differ from the last commit, what one was (ChangePeek),
    // next and previous change, and who last changed the caret's line at its end. The text is compared on a thread, a few times
    // a second at most. Base: newui::Controller. Owner: the root view (createOwned).
    class GitEditorController : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kPoll{ 200 };
        static constexpr std::chrono::milliseconds kBlamePause{ 400 };
        static constexpr std::size_t kMostText = 32u << 20;   // characters; a longer text gets no bars
        static constexpr int kRest = 3;                       // how many times as long as a comparison took, until the next

        void bind(IdeContext& context, GitController& git);
        void start();
        void shutdown();

        // Shows a file's diff with the last commit (the peek's Show Diff).
        newui::Delegate<GitEditorController, const std::string&> onShowDiff;   // the file
        // Puts the change at these lines of the file (0-based) in the staging area.
        newui::Delegate<GitEditorController, const std::string&, git::LineChange> onStageChange;

    protected:
        void beforeDestruction() override;

    private:
        using Clock = std::chrono::steady_clock;
        struct Tracked
        {
            std::string path;                 // as its tab has it
            std::string relative;             // in the repository; empty: not in it
            std::string spec;                 // "HEAD:src/a.cpp"; empty: nothing to compare with
            bool asked = false;
            std::shared_ptr<const std::wstring> committed;   // null: none yet, or not to be compared
            bool compared = false;
            bool comparing = false;
            std::uint64_t version = 0;        // the text compared last
            Clock::time_point next{};         // no comparison before this
            std::vector<git::LineChange> changes;
            std::map<std::size_t, git::BlameLine> blame;   // by committed line, 0-based
            std::vector<newui::ScopedConnection> connections;
        };

        void poll();
        void hook(CodeToolsVsix::CppEditor& editor, const std::string& path);
        void askCommitted(CodeToolsVsix::CppEditor& editor, Tracked& tracked);
        void compare(CodeToolsVsix::CppEditor& editor, Tracked& tracked);
        void clearMarks(CodeToolsVsix::CppEditor& editor);
        // The editor, if its tab is still there.
        Tracked* trackedAt(CodeToolsVsix::CppEditor* editor, const std::string& path);
        CodeToolsVsix::CppEditor* active() const;

        void showPeek(CodeToolsVsix::CppEditor& editor, std::size_t index);
        void peekAction(CodeToolsVsix::CppEditor* editor, const std::string& path, std::size_t index, std::uint64_t version, ChangePeek::Action action);
        void revert(CodeToolsVsix::CppEditor& editor, const Tracked& tracked, std::size_t index);
        void goTo(CodeToolsVsix::CppEditor& editor, const Tracked& tracked, std::size_t index);
        void step(int direction);

        void followCaret();
        void clearNote();
        void showBlame(CodeToolsVsix::CppEditor& editor, std::size_t line, const git::BlameLine* blame);

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
        newui::RunLoop* loop_ = nullptr;
        std::map<CodeToolsVsix::CppEditor*, Tracked> tracked_;
        // Where the caret was at the last poll, and since when.
        CodeToolsVsix::CppEditor* caretEditor_ = nullptr;   // compared, not used
        std::size_t caretLine_ = 0;
        std::uint64_t caretVersion_ = 0;
        Clock::time_point caretSince_{};
        bool noteShown_ = false;
        bool noteAsked_ = false;
        WorkerThread worker_;
    };
}
