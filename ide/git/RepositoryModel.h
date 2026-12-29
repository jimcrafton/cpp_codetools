#pragma once

#include <git/repository.h>

#include <newui/models.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace codetools
{
    // One row of the Repository view: a part's heading, or a thing in it.
    struct RepositoryRow
    {
        enum class Kind
        {
            Branch,
            Remote,
            Stash,
            Tag,
            Worktree,
            Setting,
            Command   // a line that does something: `id` says what
        };
        Kind kind = Kind::Branch;
        bool heading = false;
        bool group = false;    // a heading inside a part
        bool merged = false;   // a branch whose commits the main one has
        std::string text;      // "main", "Branches"
        std::string detail;    // on the right: "2 commits, not pushed"; a heading's button: "New..."
        std::string id;        // what git calls it: a branch's name, a stash's commit, a worktree's folder; a setting's command
        bool remote = false;   // a branch on a remote
        bool current = false;  // the branch that is checked out
        bool operator==(const RepositoryRow& other) const;
    };

    // What the open folder's repository holds besides its files. onChanged: anything here. UI thread only.
    // Base: newui::Model. Owner: RepositoryController (createOwned).
    class RepositoryModel : public newui::Model
    {
    public:
        static constexpr const char* kIdentity = "identity";
        static constexpr const char* kTrust = "trust";
        static constexpr const char* kDeleteMerged = "deleteMerged";

        bool ready() const { return ready_; }
        const git::RepositoryInfo& info() const { return info_; }
        const std::vector<RepositoryRow>& rows() const { return rows_; }
        // Local branches that can go: the main one has their commits, and none is checked out anywhere.
        std::vector<std::string> mergedBranches() const;

        void set(git::RepositoryInfo info, const std::string& root, bool trusted, std::int64_t now);
        void clear();

        std::size_t size() const override { return rows_.size(); }
        bool empty() const override { return rows_.empty(); }

    private:
        void addRows(const std::string& root, bool trusted, std::int64_t now);
        void addBranches(std::int64_t now);
        RepositoryRow& add(RepositoryRow::Kind kind, const std::string& text, const std::string& detail, const std::string& id);
        void addHeading(RepositoryRow::Kind kind, const std::string& text, const std::string& button, bool group = false);

        bool ready_ = false;
        git::RepositoryInfo info_;
        std::vector<RepositoryRow> rows_;
    };
}
