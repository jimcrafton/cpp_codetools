#include "HistoryModel.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <stdexcept>

namespace codetools
{
    namespace
    {
        constexpr std::size_t kNone = git::CommitGraph::kNone;

        std::string lowered(std::string text)
        {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(c < 0x80 ? std::tolower(c) : c); });
            return text;
        }

        std::string formatted(std::int64_t time, const char* format)
        {
            const std::time_t at = static_cast<std::time_t>(time);
            std::tm local{};
            char text[64] = "";
            if (localtime_s(&local, &at) == 0)
            {
                std::strftime(text, sizeof(text), format, &local);
            }
            return text[0] == '0' ? text + 1 : text;
        }

        std::string counted(std::size_t count)
        {
            return std::to_string(count) + (count == 1 ? " commit" : " commits");
        }
    }

    std::string HistoryModel::dayOf(std::int64_t time, std::int64_t now)
    {
        return formatted(time, formatted(time, "%Y") == formatted(now, "%Y") ? "%d %b" : "%d %b %Y");
    }

    std::string HistoryModel::timeOf(std::int64_t time)
    {
        return formatted(time, "%d %b %Y, %H:%M");
    }

    void HistoryModel::set(git::History history, std::int64_t now)
    {
        const std::string was = selected_ ? history_.commits[*selected_].id : history.head;
        const bool first = !selected_.has_value();
        history_ = std::move(history);
        now_ = now;
        note_ = !history_.commits.empty() ? "" : isOfFile() ? "No commit has " + file_ : "No commit yet";
        if (isOfFile())
        {
            std::vector<git::Commit> line(history_.commits.size());   // each after the next
            for (std::size_t i = 0; i < line.size(); ++i)
            {
                line[i].id = history_.commits[i].id;
                line[i].parents = beforeIt(i);
            }
            graph_ = git::CommitGraph(line);
        }
        else
        {
            graph_ = git::CommitGraph(history_.commits);
        }
        inMain_ = graph_.reachable(tipOf(history_.main));
        labels_.clear();
        for (const git::Ref& ref : history_.refs)
        {
            // The same branch at the same commit on a remote: the local one stands for both.
            const std::size_t slash = ref.name.find('/');
            const git::Ref* local = ref.kind == git::Ref::Kind::RemoteBranch && slash != std::string::npos ? history_.refNamed(ref.name.substr(slash + 1)) : nullptr;
            const std::size_t at = graph_.indexOf(ref.commit);
            if (at != kNone && (local == nullptr || local->commit != ref.commit))
            {
                labels_[at].push_back({ ref.name, ref.kind == git::Ref::Kind::Tag, ref.current });
            }
        }
        if (tipOf(branch_) == kNone)
        {
            branch_.clear();
        }
        const std::size_t at = graph_.indexOf(was);
        const bool same = !first && at != kNone;
        selected_ = at != kNone ? std::optional<std::size_t>(at) : history_.commits.empty() ? std::nullopt : std::optional<std::size_t>(0);
        if (!same)
        {
            files_.clear();
            filesRead_ = false;
        }
        lay();
        if (!same)
        {
            onSelected(*this);
        }
    }

    void HistoryModel::setNote(const std::string& note)
    {
        history_ = {};
        graph_ = {};
        labels_.clear();
        inMain_.clear();
        selected_.reset();
        files_.clear();
        filesRead_ = false;
        branch_.clear();
        opened_.clear();
        note_ = note;
        lay();
        onSelected(*this);
    }

    std::size_t HistoryModel::tipOf(const std::string& branch) const
    {
        const git::Ref* ref = branch.empty() ? nullptr : history_.refNamed(branch);
        return ref != nullptr ? graph_.indexOf(ref->commit) : kNone;
    }

    void HistoryModel::lay()
    {
        std::unordered_set<std::size_t> keep;
        for (const auto& [commit, labels] : labels_)
        {
            keep.insert(commit);
        }
        for (const std::string& id : opened_)
        {
            keep.insert(graph_.indexOf(id));
        }
        keep.insert(graph_.indexOf(history_.head));
        if (selected_)
        {
            keep.insert(*selected_);
        }
        layout_ = git::layOut(graph_, isOfFile() ? 0 : tipOf(history_.main), folded_, keep);
        rowOf_.assign(graph_.size(), 0);
        for (std::size_t r = 0; r < layout_.rows.size(); ++r)
        {
            for (const std::size_t commit : layout_.rows[r].commits)
            {
                rowOf_[commit] = r;
            }
        }
        fade();
    }

    void HistoryModel::fade()
    {
        story_ = branch_.empty() ? git::CommitGraph::Story() : graph_.storyOf(tipOf(branch_), tipOf(history_.main));
        const bool wholeMain = branch_ == history_.main;
        const std::string wanted = lowered(find_);
        found_ = 0;
        faded_.assign(layout_.rows.size(), false);
        for (std::size_t r = 0; r < layout_.rows.size(); ++r)
        {
            bool lit = false;
            for (const std::size_t at : layout_.rows[r].commits)
            {
                const git::Commit& commit = history_.commits[at];
                const bool theirs = branch_.empty() || (wholeMain ? inMain_[at] : story_.own[at] || at == story_.into);
                const bool has = wanted.empty() || lowered(commit.subject).find(wanted) != std::string::npos || lowered(commit.author).find(wanted) != std::string::npos ||
                                 commit.id.compare(0, wanted.size(), wanted) == 0;
                lit = lit || (theirs && has);
                found_ += theirs && has ? 1 : 0;
            }
            faded_[r] = !lit;
        }
        onChanged(*this);
    }

    void HistoryModel::setFolded(bool folded)
    {
        folded_ = folded;
        opened_.clear();
        lay();
    }

    void HistoryModel::unfold(std::size_t row)
    {
        for (const std::size_t commit : layout_.rows[row].commits)
        {
            opened_.insert(history_.commits[commit].id);
        }
        lay();
    }

    void HistoryModel::setBranch(const std::string& name)
    {
        if (name != branch_)
        {
            branch_ = tipOf(name) != kNone ? name : std::string();
            fade();
        }
    }

    void HistoryModel::setFind(const std::string& text)
    {
        if (text != find_)
        {
            find_ = text;
            fade();
        }
    }

    std::size_t HistoryModel::nextLit(std::size_t row, int direction) const
    {
        const std::size_t count = layout_.rows.size();
        for (std::size_t i = 1; i < count; ++i)
        {
            const std::size_t at = (row + (direction > 0 ? i : count - i)) % count;
            if (!faded_[at])
            {
                return at;
            }
        }
        return row;
    }

    std::optional<std::size_t> HistoryModel::selectedRow() const
    {
        return selected_ ? std::optional<std::size_t>(rowOf_[*selected_]) : std::nullopt;
    }

    void HistoryModel::select(std::size_t commit)
    {
        if (commit >= graph_.size())
        {
            throw std::runtime_error("HistoryModel::select: no such commit");
        }
        if (selected_ == commit)
        {
            return;
        }
        selected_ = commit;
        files_.clear();
        filesRead_ = false;
        const std::size_t row = rowOf_[commit];
        if (layout_.rows[row].folded())
        {
            unfold(row);
        }
        else
        {
            opened_.insert(history_.commits[commit].id);   // stays a row of its own when another is selected
            onChanged(*this);
        }
        onSelected(*this);
    }

    void HistoryModel::selectRow(std::size_t row)
    {
        select(layout_.rows[row].commits.front());
    }

    void HistoryModel::setFiles(std::size_t commit, std::vector<git::ComparedFile> files)
    {
        if (selected_ == commit)
        {
            files_ = std::move(files);
            filesRead_ = true;
            onFilesChanged(*this);
        }
    }

    const git::ComparedFile* HistoryModel::change() const
    {
        return isOfFile() && selected_ ? &history_.changes[*selected_] : nullptr;
    }

    std::vector<std::string> HistoryModel::beforeIt(std::size_t commit) const
    {
        if (!isOfFile())
        {
            return history_.commits[commit].parents;
        }
        return commit + 1 < history_.commits.size() ? std::vector<std::string>{ history_.commits[commit + 1].id } : std::vector<std::string>();
    }

    const std::vector<HistoryModel::Label>& HistoryModel::labelsOf(std::size_t commit) const
    {
        static const std::vector<Label> kNoLabels;
        const auto it = labels_.find(commit);
        return it != labels_.end() ? it->second : kNoLabels;
    }

    std::vector<std::string> HistoryModel::branchNames() const
    {
        std::vector<std::string> names;
        if (tipOf(history_.main) != kNone)
        {
            names.push_back(history_.main);
        }
        for (const git::Ref::Kind kind : { git::Ref::Kind::Branch, git::Ref::Kind::RemoteBranch })
        {
            for (const git::Ref& ref : history_.refs)
            {
                if (ref.kind == kind && ref.name != history_.main && graph_.indexOf(ref.commit) != kNone)
                {
                    names.push_back(ref.name);
                }
            }
        }
        return names;
    }

    std::string HistoryModel::textOf(std::size_t row) const
    {
        const git::GraphRow& shown = layout_.rows[row];
        const std::string& newest = history_.commits[shown.commits.front()].subject;
        if (isOfFile() && !shown.folded() && !history_.changes[shown.commits.front()].oldPath.empty())
        {
            return newest + "  (was " + history_.changes[shown.commits.front()].oldPath + ")";
        }
        return shown.folded() ? counted(shown.commits.size()) + " in a row: " + history_.commits[shown.commits.back()].subject + " ... " + newest : newest;
    }

    std::string HistoryModel::dateOf(std::size_t row) const
    {
        const git::GraphRow& shown = layout_.rows[row];
        const std::string newest = dayOf(history_.commits[shown.commits.front()].time, now_);
        const std::string oldest = dayOf(history_.commits[shown.commits.back()].time, now_);
        if (isOfFile() && !shown.folded())
        {
            return authorOf(shown.commits.front()) + ", " + newest;
        }
        return newest == oldest ? newest : oldest + " - " + newest;
    }

    std::string HistoryModel::authorOf(std::size_t commit) const
    {
        const git::Commit& one = history_.commits[commit];
        return !one.email.empty() && one.email == history_.userEmail ? "You" : one.author;
    }

    std::string HistoryModel::about() const
    {
        if (!note_.empty())
        {
            return note_;
        }
        if (!find_.empty())
        {
            return found_ == 0 ? "No commit has \"" + find_ + "\"" : counted(found_) + (found_ == 1 ? " has \"" : " have \"") + find_ + "\"" + (branch_.empty() ? "" : " in " + branch_);
        }
        if (isOfFile())
        {
            std::unordered_set<std::string> people;
            for (const git::Commit& commit : history_.commits)
            {
                people.insert(commit.email);
            }
            return file_ + ": " + (history_.more ? "the last " : "") + counted(graph_.size()) + (people.size() > 1 ? " by " + std::to_string(people.size()) + " people" : "") +
                   " since " + dayOf(history_.commits.back().time, now_) + ".";
        }
        if (branch_.empty() || branch_ == history_.main)
        {
            const std::string cut = history_.more ? "The last " + counted(graph_.size()) + "; older ones aren't shown." : counted(graph_.size()) + ".";
            return branch_.empty() ? cut + " Pick a branch to see only its own commits." : branch_ + ": the line on the left.";
        }
        if (story_.into == kNone)
        {
            return branch_ + ": " + counted(story_.count) + " not in " + history_.main + ".";
        }
        if (story_.straight)
        {
            return branch_ + ": in " + history_.main + ", which moved straight on from it, so it has no line of its own.";
        }
        const git::Commit& into = history_.commits[story_.into];
        return branch_ + ": " + counted(story_.count) + ", in " + history_.main + " since " + dayOf(into.time, now_) + " (" + into.subject + ").";
    }
}
