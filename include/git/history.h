// The commits of a repository and how they hang together: what a branch has that the main one hasn't, where it went in,
// and the lines of the graph. Read with Client::query().
#pragma once

#include <git/client.h>
#include <git/repository.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace git {

struct Commit {
    std::string id;
    std::vector<std::string> parents;
    std::int64_t time = 0;
    std::string author;
    std::string email;
    std::string subject;
};

struct Ref {
    enum class Kind {
        Branch,
        RemoteBranch,
        Tag
    };
    std::string name;     // "main", "origin/main", "v1"
    std::string commit;   // a tag's: the one it is on
    Kind kind = Kind::Branch;
    bool current = false;
};

struct History {
    std::vector<Commit> commits;   // a commit is before its parents
    std::vector<Ref> refs;
    std::string main;              // the main branch's name; empty: none
    std::string head;              // the commit that is checked out
    std::string userEmail;
    bool more = false;             // older ones were left out
    std::vector<ComparedFile> changes;   // of one file, by commit: what each did to it

    const Ref* refNamed(const std::string& name) const;
};

constexpr std::size_t kMaxHistory = 50000;
History readHistory(Client& client, std::size_t limit = kMaxHistory);
// The commits that changed one file (its path in the repository), newest first, through its renames. No refs, no main branch.
History readFileHistory(Client& client, const std::string& path, std::size_t limit = kMaxHistory);
// What a commit changed, against its first parent; for the first commit, all it has.
Comparison filesOf(Client& client, const Commit& commit);
// Changes when a branch, a tag or what is checked out does.
std::string historyStamp(Client& client);
std::string headOf(Client& client);
// The parts of it, for tests. `output`: records that end in a zero byte, of fields separated by \x01.
std::vector<Commit> parseCommits(const std::string& output);
// Of log --name-status -z, where each commit's fields come after \x02. `path`: the file's name now.
History parseFileHistory(const std::string& output, const std::string& path);
// Commits before their parents, one line of work after the other; those given first come first where nothing decides.
std::vector<Commit> inGraphOrder(std::vector<Commit> commits);

// Which branch is the main one: where a remote's HEAD points, else main or master, else the one checked out.
// `remoteHead`: "origin/main", or empty.
std::string mainBranchOf(const std::vector<Ref>& refs, const std::string& remoteHead);

// The commits by number, with their parents and children.
class CommitGraph {
public:
    static constexpr std::size_t kNone = static_cast<std::size_t>(-1);

    CommitGraph() = default;
    explicit CommitGraph(const std::vector<Commit>& commits);

    std::size_t size() const { return parents_.size(); }
    std::size_t indexOf(const std::string& id) const;                                   // kNone: not among them
    const std::vector<std::size_t>& parents(std::size_t i) const { return parents_[i]; }   // those that are among them
    const std::vector<std::size_t>& children(std::size_t i) const { return children_[i]; }

    // Itself and all before it.
    std::vector<bool> reachable(std::size_t from) const;

    struct Story {
        std::vector<bool> own;        // the branch's own commits
        std::size_t count = 0;
        std::size_t into = kNone;     // the main line's commit that brought them in; kNone: not in the main branch
        bool straight = false;        // the main branch moved straight on from it: it has no line of its own
    };
    // What the branch at `tip` has of its own, against the main branch at `main`.
    Story storyOf(std::size_t tip, std::size_t main) const;

private:
    std::vector<std::vector<std::size_t>> parents_;
    std::vector<std::vector<std::size_t>> children_;
    std::unordered_map<std::string, std::size_t> index_;
};

// A line in a row's upper or lower half, from one lane to another.
struct GraphLine {
    std::size_t from = 0;
    std::size_t to = 0;
    std::size_t color = 0;   // 0: the main branch's; others count up
    bool operator==(const GraphLine& o) const { return from == o.from && to == o.to && color == o.color; }
};
struct GraphRow {
    std::vector<std::size_t> commits;   // one, or a run of them folded into this row, the newest first
    std::size_t lane = 0;
    std::size_t color = 0;
    bool merge = false;
    std::vector<GraphLine> above;       // from the row's top to its middle
    std::vector<GraphLine> below;       // from there to its bottom
    bool folded() const { return commits.size() > 1; }
};
struct GraphLayout {
    std::vector<GraphRow> rows;
    std::size_t lanes = 0;
};
// The rows of the graph. `main`: its line is always the first lane (kNone: no such line). `fold`: commits in a row that nothing
// branches from or ends at become one row, but for those in `keep`.
GraphLayout layOut(const CommitGraph& graph, std::size_t main, bool fold, const std::unordered_set<std::size_t>& keep);

}  // namespace git
