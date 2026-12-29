#pragma once

#include <git/history.h>
#include <git/repository.h>

#include <newui/models.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace codetools
{
    // The History tab's commits, as rows of a graph, and what of them the user looks at. onChanged: the rows or how they look.
    // Base: newui::Model. Owner: HistoryController (createOwned).
    class HistoryModel : public newui::Model
    {
    public:
        static constexpr std::size_t kShortId = 8;   // characters

        struct Label
        {
            std::string name;
            bool tag = false;
            bool current = false;   // the branch that is checked out
        };

        // `file`: its commits only (git::readFileHistory()), in one line; empty: the repository's.
        explicit HistoryModel(std::string file = {}) : file_(std::move(file)) {}
        const std::string& file() const { return file_; }
        bool isOfFile() const { return !file_.empty(); }

        newui::Delegate<HistoryModel> onSelected;       // another commit
        newui::Delegate<HistoryModel> onFilesChanged;

        // What was selected and unfolded stays so where it still is.
        void set(git::History history, std::int64_t now);
        // Nothing to show: `note` says why.
        void setNote(const std::string& note);

        const git::History& history() const { return history_; }
        const git::CommitGraph& graph() const { return graph_; }
        const git::GraphLayout& layout() const { return layout_; }
        const git::Commit& commitOf(std::size_t row) const { return history_.commits[layout_.rows[row].commits.front()]; }
        std::size_t size() const override { return layout_.rows.size(); }
        bool empty() const override { return layout_.rows.empty(); }

        // Commits in a row that nothing branches from are one row.
        bool folded() const { return folded_; }
        void setFolded(bool folded);
        void unfold(std::size_t row);

        // Only this branch's own commits are not faded; empty: all.
        const std::string& branch() const { return branch_; }
        void setBranch(const std::string& name);
        // Only commits with this in their text, author or id aren't.
        const std::string& find() const { return find_; }
        void setFind(const std::string& text);
        bool isFaded(std::size_t row) const { return faded_[row]; }
        // The next row that isn't, down or up from `row` and round again; `row` when there is no other.
        std::size_t nextLit(std::size_t row, int direction) const;

        std::optional<std::size_t> selected() const { return selected_; }   // a commit
        std::optional<std::size_t> selectedRow() const;
        void select(std::size_t commit);
        void selectRow(std::size_t row);   // of a commit; a folded one opens

        // The files of the selected commit, against its first parent.
        const std::vector<git::ComparedFile>& files() const { return files_; }
        bool filesRead() const { return filesRead_; }
        void setFiles(std::size_t commit, std::vector<git::ComparedFile> files);

        // What the selected commit did to file(); null: none selected, or not of a file.
        const git::ComparedFile* change() const;
        // Those a commit comes after: its parents, or the one that changed file() before it.
        std::vector<std::string> beforeIt(std::size_t commit) const;
        const std::vector<Label>& labelsOf(std::size_t commit) const;
        std::vector<std::string> branchNames() const;   // the main one first, then those here, then those on remotes
        std::string textOf(std::size_t row) const;
        std::string dateOf(std::size_t row) const;
        std::string authorOf(std::size_t commit) const;   // "You" for the user
        std::string about() const;                        // the line over the graph
        bool inMain(std::size_t commit) const { return commit < inMain_.size() && inMain_[commit]; }

        static std::string dayOf(std::int64_t time, std::int64_t now);   // "24 Dec", with the year when it isn't this one
        static std::string timeOf(std::int64_t time);                    // "24 Dec 2026, 13:58"

    private:
        std::size_t tipOf(const std::string& branch) const;
        void lay();
        void fade();

        std::string file_;
        git::History history_;
        git::CommitGraph graph_;
        git::GraphLayout layout_;
        std::vector<std::size_t> rowOf_;            // by commit
        std::vector<bool> faded_;                   // by row
        std::vector<bool> inMain_;                  // by commit
        std::unordered_map<std::size_t, std::vector<Label>> labels_;
        std::string note_;
        std::int64_t now_ = 0;
        bool folded_ = true;
        std::unordered_set<std::string> opened_;    // commits taken out of a fold
        std::string branch_;
        git::CommitGraph::Story story_;             // of branch_
        std::string find_;
        std::size_t found_ = 0;
        std::optional<std::size_t> selected_;
        std::vector<git::ComparedFile> files_;
        bool filesRead_ = false;
    };
}
