#include "GitModel.h"

#include <paths/paths.h>

#include <algorithm>
#include <system_error>

namespace codetools
{
    namespace fs = std::filesystem;

    namespace
    {
        constexpr std::size_t kShortId = 8;

        // `path` below `root`, whatever their case; empty when it isn't.
        std::string below(const fs::path& path, const fs::path& root)
        {
            const std::wstring whole = path.lexically_normal().wstring();
            const std::wstring top = root.lexically_normal().wstring();
            if (top.empty() || !paths::isUnder(whole, top) || whole.size() <= top.size())
            {
                return std::string();
            }
            return fs::path(whole.substr(top.size())).relative_path().generic_u8string();
        }
    }

    std::string GitModel::relative(const std::string& path) const
    {
        if (root_.empty() || path.empty())
        {
            return std::string();
        }
        // git's names have a case of their own: the disk's, which a tab's path needn't have.
        const fs::path file = fs::u8path(path);
        std::error_code ec;
        const fs::path real = fs::canonical(file, ec);
        const std::string found = ec ? std::string() : below(real, realRoot_);
        return !found.empty() ? found : below(file, root_);
    }

    std::string GitModel::absolute(const std::string& relativePath) const
    {
        return (root_ / fs::u8path(relativePath)).make_preferred().u8string();
    }

    const git::StatusEntry* GitModel::entryOf(const std::string& relativePath) const
    {
        const auto it = byPath_.find(relativePath);
        return it != byPath_.end() ? &status_.entries[it->second] : nullptr;
    }

    std::size_t GitModel::stagedCount() const
    {
        return static_cast<std::size_t>(std::count_if(status_.entries.begin(), status_.entries.end(),
                                                      [](const git::StatusEntry& entry) { return entry.isStaged(); }));
    }

    std::size_t GitModel::changedCount() const
    {
        return static_cast<std::size_t>(std::count_if(status_.entries.begin(), status_.entries.end(),
                                                      [](const git::StatusEntry& entry) { return !entry.ignored; }));
    }

    std::string GitModel::branchText() const
    {
        return !status_.branch.empty() ? status_.branch : status_.commit.empty() ? "no commit yet" : "at " + status_.commit.substr(0, kShortId);
    }

    void GitModel::setNone(const std::string& note)
    {
        state_ = State::None;
        note_ = note;
        root_.clear();
        realRoot_.clear();
        status_ = git::Status();
        byPath_.clear();
        merge_ = git::MergeState();
        conflicts_.clear();
        onChanged(*this);
    }

    void GitModel::setReading(const fs::path& root)
    {
        setNone(std::string());
        state_ = State::Reading;
        root_ = root;
        std::error_code ec;
        realRoot_ = fs::canonical(root, ec);
        onChanged(*this);
    }

    std::size_t GitModel::conflictedCount() const
    {
        return static_cast<std::size_t>(std::count_if(status_.entries.begin(), status_.entries.end(),
                                                      [](const git::StatusEntry& entry) { return entry.conflicted; }));
    }

    std::size_t GitModel::conflictsIn(const std::string& relativePath) const
    {
        const auto it = conflicts_.find(relativePath);
        return it != conflicts_.end() ? it->second : 0;
    }

    void GitModel::setStatus(git::Status status, git::MergeState merge, std::map<std::string, std::size_t> conflicts)
    {
        const bool first = state_ != State::Ready;
        if (!first && status == status_ && merge == merge_ && conflicts == conflicts_)
        {
            return;
        }
        state_ = State::Ready;
        status_ = std::move(status);
        merge_ = std::move(merge);
        conflicts_ = std::move(conflicts);
        byPath_.clear();
        for (std::size_t i = 0; i < status_.entries.size(); ++i)
        {
            byPath_[status_.entries[i].path] = i;
        }
        onChanged(*this);
    }

    void GitModel::setAction(const std::string& action)
    {
        action_ = action;
        onChanged(*this);
    }
}
