#pragma once

#include "../IdeContext.h"
#include "MergeView.h"

#include <newui/controllers.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>

namespace newui
{
    class RunLoop;
}

namespace codetools
{
    class ClaudeController;
    class ConflictController;
    class GitController;
    class GitDiffController;

    // The merge editor's tabs: reads the three versions, writes the result through the file's own editor (so it can be undone there
    // too), stages it, goes on to the next file, and has Claude combine the two sides of a conflict. Base: newui::Controller. Owner:
    // the root view (createOwned).
    class MergeController : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kPoll{ 500 };

        void bind(IdeContext& context, GitController& git, GitDiffController& diffs, ConflictController& conflicts, ClaudeController& claude);
        void start();
        void shutdown();

        // `relative`: as git names the file. Shows its tab when it is open.
        void open(const std::string& relative);

        newui::Delegate<MergeController, bool> onLayoutChosen;   // the result in the middle

    protected:
        void beforeDestruction() override;

    private:
        // What Claude was asked about.
        struct Asked
        {
            std::string relative;
            std::shared_ptr<const MergeData> data;
            std::size_t part = 0;
        };

        std::wstring tabPath(const std::string& relative) const;
        std::string absolute(const std::string& relative) const;
        MergeView* viewOf(const std::string& relative) const;
        MergeView* active() const;
        bool isOpen(const MergeView* view) const;
        void read(const std::string& relative, bool select);
        void show(const std::string& relative, std::shared_ptr<const MergeData> data, bool select);
        void hook(MergeView& view);
        void name(MergeView& view) const;
        // The file's text as its editor has it, with "\n"; nothing when it can't be opened as text.
        std::optional<std::wstring> textNow(const std::string& relative, bool open) const;
        bool save(MergeView& view);
        void stage(MergeView& view);
        void ask(MergeView& view, std::size_t part);
        void answered(const std::string& answer);
        void poll();

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
        ConflictController* conflicts_ = nullptr;
        ClaudeController* claude_ = nullptr;
        newui::RunLoop* loop_ = nullptr;
        std::optional<Asked> asked_;
        std::string staged_;   // from here, until git's status says so
    };
}
