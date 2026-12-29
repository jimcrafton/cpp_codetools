// What a repository holds besides its files: branches, remotes, stashes, tags, worktrees, and who commits. Read with
// Client::query(), so nothing the repository names runs and nothing leaves this computer.
#pragma once

#include <git/client.h>
#include <git/status.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace git {

struct Branch {
    std::string name;       // "main", "origin/main"
    bool remote = false;
    bool current = false;
    std::string upstream;   // "origin/main"; empty: none
    bool gone = false;      // it has one that isn't there any more
    std::size_t ahead = 0;
    std::size_t behind = 0;
    std::string commit;
    std::int64_t time = 0;  // its last commit's
    std::string subject;
    // Against the main branch (RepositoryInfo::main).
    std::size_t notInMain = 0;     // its commits that the main one doesn't have
    bool inMain = false;           // it has them all
    std::int64_t inMainSince = 0;  // when they were merged; 0: not known, or it has no line of its own
};

struct Remote {
    std::string name;
    std::string url;   // without a password that was in it
};

struct Stash {
    std::string commit;    // stays the same when others go; stash@{n} doesn't
    std::string message;   // "On main: trying"
    std::int64_t time = 0;
};

struct Tag {
    std::string name;
    std::string commit;
    std::int64_t time = 0;
};

struct Worktree {
    std::string path;
    std::string branch;     // empty: not on one
    bool main = false;      // the one the others were made from
    bool locked = false;
    bool prunable = false;  // its folder is gone
};

struct RepositoryInfo {
    std::string main;                 // the main branch; empty: none
    std::vector<Branch> branches;     // local, then remote; the last used first
    std::vector<Remote> remotes;
    std::vector<Stash> stashes;       // stash@{0} first
    std::vector<Tag> tags;            // the newest first
    std::vector<Worktree> worktrees;
    std::string userName;             // who commits here; empty: not set
    std::string userEmail;
    bool ownName = false;             // set for this repository only
    bool ownEmail = false;
    bool merging = false;             // a merge waits for its commit

    const Branch* currentBranch() const;
};

// `before`: what it said last, to save asking again what can't have changed.
RepositoryInfo readRepository(Client& client, const RepositoryInfo* before = nullptr);
// The parts of it, for tests.
std::vector<Branch> parseBranches(const std::string& output);
std::vector<Worktree> parseWorktrees(const std::string& output);

// An address without the password in "https://user:password@host/".
std::string withoutPassword(const std::string& url);
// Where an address leads: "github.com"; empty for a folder.
std::string hostOf(const std::string& url);
bool isSsh(const std::string& url);
// The other form of an address on a web host: "git@host:owner/name.git" and "https://host/owner/name.git". Empty: there is none.
std::string sshAddress(const std::string& url);
std::string webAddress(const std::string& url);   // the page: https, no ".git"; empty for what isn't a plain host and path

// A name the user typed, safe to hand to git: not empty, not an option.
bool isPlainName(const std::string& name);

// One file that differs between two commits.
struct ComparedFile {
    std::string path;
    std::string oldPath;   // of a rename
    FileState state = FileState::Modified;
    std::string from;      // the commits to compare it in; empty: it isn't in one
    std::string to;
};
// Between two commits. `ok` false: they can't be compared.
struct Comparison {
    bool ok = false;
    std::vector<ComparedFile> files;
};
std::vector<ComparedFile> parseNameStatus(const std::string& output, const std::string& from, const std::string& to);   // of diff --name-status -z
Comparison compareCommits(Client& client, const std::string& from, const std::string& to);
// What `branch` has that `base` hasn't: since they parted.
Comparison compareBranches(Client& client, const std::string& base, const std::string& branch);
// What a stash holds, its untracked files too.
Comparison compareStash(Client& client, const std::string& commit);

}  // namespace git
