#pragma once

#include <git/conflicts.h>
#include <git/status.h>

#include <newui/models.h>

#include <cstddef>
#include <filesystem>
#include <map>
#include <string>

namespace codetools
{
    // The open folder's repository as the last `git status` told it. onChanged: anything here. UI thread only.
    // Base: newui::Model. Owner: GitController (createOwned).
    class GitModel : public newui::Model
    {
    public:
        enum class State
        {
            None,      // no folder, no git, not a repository, or not used for it: note() says which
            Reading,   // no status yet
            Ready
        };

        State state() const { return state_; }
        bool ready() const { return state_ == State::Ready; }
        const std::string& note() const { return note_; }
        // The work tree's top; empty without a repository.
        const std::filesystem::path& root() const { return root_; }
        const git::Status& status() const { return status_; }
        // What git is in the middle of, and the files it has in conflict.
        const git::MergeState& merge() const { return merge_; }
        std::size_t conflictedCount() const;
        // Conflicts with markers in a file of those, as saved; 0: none are left, or it never had any.
        std::size_t conflictsIn(const std::string& relativePath) const;
        // The user's git command that runs now ("Push"); empty: none.
        const std::string& action() const { return action_; }

        // A file as git names it ("src/a.cpp"); empty when it isn't in the work tree.
        std::string relative(const std::string& path) const;
        // An entry's file.
        std::string absolute(const std::string& relativePath) const;
        // Null: nothing changed in it.
        const git::StatusEntry* entryOf(const std::string& relativePath) const;
        std::size_t stagedCount() const;
        std::size_t changedCount() const;   // staged or not, untracked files too; not ignored ones

        // "main", or the commit when it isn't on a branch.
        std::string branchText() const;

        void setNone(const std::string& note);
        void setReading(const std::filesystem::path& root);
        void setStatus(git::Status status, git::MergeState merge = {}, std::map<std::string, std::size_t> conflicts = {});
        void setAction(const std::string& action);

        std::size_t size() const override { return status_.entries.size(); }
        bool empty() const override { return status_.entries.empty(); }

    private:
        State state_ = State::None;
        std::string note_;
        std::filesystem::path root_;
        std::filesystem::path realRoot_;   // links followed, in the disk's own case
        git::Status status_;
        std::map<std::string, std::size_t> byPath_;
        git::MergeState merge_;
        std::map<std::string, std::size_t> conflicts_;
        std::string action_;
    };
}
