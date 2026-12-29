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

        std::string counted(std::size_t count, const char* one)
        {
            return std::to_string(count) + " " + one + (count == 1 ? "" : "s");
        }

        // How a branch stands against the main one, and what of it isn't on its remote.
        std::string standOf(const git::Branch& branch, std::int64_t now)
        {
            std::string text = !branch.inMain ? counted(branch.notInMain, "commit") : branch.inMainSince != 0 ? "merged " + git::relativeDate(branch.inMainSince, now) : "";
            const auto also = [&text](const std::string& more) { text += (text.empty() ? "" : ", ") + more; };
            if (branch.remote || (branch.inMain && branch.upstream.empty()))
            {
                return text;
            }
            if (branch.upstream.empty())
            {
                also("not pushed");
            }
            if (branch.ahead > 0)
            {
                also(std::to_string(branch.ahead) + " to push");
            }
            if (branch.behind > 0)
            {
                also(std::to_string(branch.behind) + " to pull");
            }
            return text;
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
        return std::tie(kind, heading, group, merged, text, detail, id, remote, current) ==
               std::tie(o.kind, o.heading, o.group, o.merged, o.text, o.detail, o.id, o.remote, o.current);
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

    RepositoryRow& RepositoryModel::add(Kind kind, const std::string& text, const std::string& detail, const std::string& id)
    {
        RepositoryRow row;
        row.kind = kind;
        row.text = text;
        row.detail = detail;
        row.id = id;
        rows_.push_back(std::move(row));
        return rows_.back();
    }

    void RepositoryModel::addHeading(Kind kind, const std::string& text, const std::string& button, bool group)
    {
        RepositoryRow& row = add(kind, text, button, "");
        row.heading = true;
        row.group = group;
    }

    std::vector<std::string> RepositoryModel::mergedBranches() const
    {
        std::vector<std::string> names;
        for (const git::Branch& branch : info_.branches)
        {
            const bool used = std::any_of(info_.worktrees.begin(), info_.worktrees.end(), [&branch](const git::Worktree& tree) { return tree.branch == branch.name; });
            if (!branch.remote && branch.inMain && !branch.current && !used && branch.name != info_.main)
            {
                names.push_back(branch.name);
            }
        }
        return names;
    }

    void RepositoryModel::addBranches(std::int64_t now)
    {
        const auto show = [this](const git::Branch& branch, const std::string& detail) {
            RepositoryRow& row = add(Kind::Branch, branch.name, detail, branch.name);
            row.remote = branch.remote;
            row.current = branch.current;
            row.merged = branch.inMain && branch.name != info_.main;
        };
        addHeading(Kind::Branch, "Branches", "New...");
        std::string mainUpstream;
        for (const git::Branch& branch : info_.branches)
        {
            if (branch.name == info_.main)
            {
                show(branch, branch.remote ? "remote" : trackOf(branch));
                mainUpstream = branch.upstream;
                break;
            }
        }
        for (const bool remote : { false, true })
        {
            bool headed = !remote;
            for (const bool merged : { false, true })
            {
                bool grouped = false;
                for (const git::Branch& branch : info_.branches)
                {
                    if (branch.remote != remote || branch.inMain != merged || branch.name == info_.main || (remote && branch.name == mainUpstream))
                    {
                        continue;
                    }
                    if (!headed)
                    {
                        addHeading(Kind::Branch, "Branches on remotes", "");
                        headed = true;
                    }
                    if (!grouped)
                    {
                        addHeading(Kind::Branch, (merged ? "In " : "Not in ") + info_.main, "", true);
                        grouped = true;
                    }
                    show(branch, standOf(branch, now));
                }
            }
            const std::size_t merged = remote ? 0 : mergedBranches().size();
            if (merged > 0)
            {
                add(Kind::Command, merged == 1 ? "Delete the merged branch..." : "Delete the " + std::to_string(merged) + " merged branches...", "", kDeleteMerged);
            }
        }
    }

    void RepositoryModel::addRows(const std::string& root, bool trusted, std::int64_t now)
    {
        addBranches(now);
        addHeading(Kind::Remote, "Remotes", "Add...");
        for (const git::Remote& remote : info_.remotes)
        {
            const std::string host = git::hostOf(remote.url);
            add(Kind::Remote, remote.name, host.empty() ? remote.url : std::string(git::isSsh(remote.url) ? "SSH, " : "HTTPS, ") + host, remote.name);
        }
        addHeading(Kind::Stash, "Stashes", "Stash...");
        for (const git::Stash& stash : info_.stashes)
        {
            add(Kind::Stash, stashText(stash.message), git::relativeDate(stash.time, now), stash.commit);
        }
        addHeading(Kind::Tag, "Tags", "New...");
        for (const git::Tag& tag : info_.tags)
        {
            add(Kind::Tag, tag.name, git::relativeDate(tag.time, now), tag.name);
        }
        addHeading(Kind::Worktree, "Worktrees", "Add...");
        for (const git::Worktree& tree : info_.worktrees)
        {
            if (!samePlace(tree.path, root))
            {
                add(Kind::Worktree, std::filesystem::u8path(tree.path).filename().u8string(),
                    tree.prunable ? "its folder is gone" : tree.branch.empty() ? "no branch" : tree.branch, tree.path);
            }
        }
        addHeading(Kind::Setting, "Settings", "");
        add(Kind::Setting, "Commits as", info_.userName.empty() ? "not set" : info_.userName, kIdentity);
        add(Kind::Setting, "Folder's git settings", trusted ? "trusted" : "not trusted", kTrust);
    }
}
