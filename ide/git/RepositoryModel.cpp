#include "RepositoryModel.h"

#include <algorithm>
#include <filesystem>
#include <tuple>

namespace codetools
{
    namespace
    {
        using Kind = RepositoryRow::Kind;

        std::string trackOf(const git::Branch& branch)
        {
            if (branch.upstream.empty())
            {
                return "no upstream";
            }
            if (branch.gone)
            {
                return "upstream is gone";
            }
            std::string text = branch.ahead > 0 ? std::to_string(branch.ahead) + " ahead" : std::string();
            if (branch.behind > 0)
            {
                text += (text.empty() ? "" : ", ") + std::to_string(branch.behind) + " behind";
            }
            return text.empty() ? "up to date" : text;
        }

        // "On main: trying" is "trying".
        std::string stashText(const std::string& message)
        {
            const std::size_t colon = message.rfind("On ", 0) == 0 ? message.find(": ") : std::string::npos;
            return colon == std::string::npos ? message : message.substr(colon + 2);
        }

        bool samePlace(const std::string& a, const std::string& b)
        {
            std::error_code ec;
            return a == b || std::filesystem::equivalent(std::filesystem::u8path(a), std::filesystem::u8path(b), ec);
        }
    }

    bool RepositoryRow::operator==(const RepositoryRow& o) const
    {
        return std::tie(kind, heading, text, detail, id, remote, current) == std::tie(o.kind, o.heading, o.text, o.detail, o.id, o.remote, o.current);
    }

    void RepositoryModel::set(git::RepositoryInfo info, const std::string& root, bool trusted, std::int64_t now)
    {
        info_ = std::move(info);
        ready_ = true;
        rows_.clear();
        addRows(root, trusted, now);
        onChanged(*this);
    }

    void RepositoryModel::clear()
    {
        if (!ready_)
        {
            return;
        }
        ready_ = false;
        info_ = {};
        rows_.clear();
        onChanged(*this);
    }

    void RepositoryModel::addRows(const std::string& root, bool trusted, std::int64_t now)
    {
        const auto heading = [this](Kind kind, const char* text, const char* button) {
            RepositoryRow row;
            row.kind = kind;
            row.heading = true;
            row.text = text;
            row.detail = button;
            rows_.push_back(std::move(row));
        };
        const auto add = [this](Kind kind, const std::string& text, const std::string& detail, const std::string& id) -> RepositoryRow& {
            RepositoryRow row;
            row.kind = kind;
            row.text = text;
            row.detail = detail;
            row.id = id;
            rows_.push_back(std::move(row));
            return rows_.back();
        };
        heading(Kind::Branch, "Branches", "New...");
        for (const git::Branch& branch : info_.branches)
        {
            // One that a local branch follows is that one's row.
            const bool followed = branch.remote && std::any_of(info_.branches.begin(), info_.branches.end(),
                                                               [&branch](const git::Branch& other) { return !other.remote && other.upstream == branch.name; });
            if (!followed)
            {
                RepositoryRow& row = add(Kind::Branch, branch.name, branch.remote ? "remote" : trackOf(branch), branch.name);
                row.remote = branch.remote;
                row.current = branch.current;
            }
        }
        heading(Kind::Remote, "Remotes", "Add...");
        for (const git::Remote& remote : info_.remotes)
        {
            const std::string host = git::hostOf(remote.url);
            add(Kind::Remote, remote.name, host.empty() ? remote.url : std::string(git::isSsh(remote.url) ? "SSH, " : "HTTPS, ") + host, remote.name);
        }
        heading(Kind::Stash, "Stashes", "Stash...");
        for (const git::Stash& stash : info_.stashes)
        {
            add(Kind::Stash, stashText(stash.message), git::relativeDate(stash.time, now), stash.commit);
        }
        heading(Kind::Tag, "Tags", "New...");
        for (const git::Tag& tag : info_.tags)
        {
            add(Kind::Tag, tag.name, git::relativeDate(tag.time, now), tag.name);
        }
        heading(Kind::Worktree, "Worktrees", "Add...");
        for (const git::Worktree& tree : info_.worktrees)
        {
            if (!samePlace(tree.path, root))
            {
                add(Kind::Worktree, std::filesystem::u8path(tree.path).filename().u8string(),
                    tree.prunable ? "its folder is gone" : tree.branch.empty() ? "no branch" : tree.branch, tree.path);
            }
        }
        heading(Kind::Setting, "Settings", "");
        add(Kind::Setting, "Commits as", info_.userName.empty() ? "not set" : info_.userName, kIdentity);
        add(Kind::Setting, "Folder's git settings", trusted ? "trusted" : "not trusted", kTrust);
    }
}
