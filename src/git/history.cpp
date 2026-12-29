#include <git/history.h>

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace git {

namespace {

constexpr const char* kCommitFormat = "%H%x01%P%x01%ct%x01%an%x01%ae%x01%s";

std::vector<std::string> split(const std::string& text, char end) {
    std::vector<std::string> parts;
    for (std::size_t from = 0; from <= text.size();) {
        std::size_t at = text.find(end, from);
        at = at == std::string::npos ? text.size() : at;
        parts.push_back(text.substr(from, at - from));
        from = at + 1;
    }
    return parts;
}

std::string asked(Client& client, const std::vector<std::string>& args) {
    const Output output = client.query(args);
    return output.ok() ? output.out : std::string();
}

std::string firstLine(const std::string& text) {
    return text.substr(0, text.find_first_of("\r\n"));
}

bool startsWith(const std::string& text, const char* start) {
    return text.rfind(start, 0) == 0;
}

}  // namespace

const Ref* History::refNamed(const std::string& name) const {
    const auto it = std::find_if(refs.begin(), refs.end(), [&name](const Ref& ref) { return ref.name == name && ref.kind != Ref::Kind::Tag; });
    return it != refs.end() ? &*it : nullptr;
}

// The fields of kCommitFormat.
bool parseCommit(const std::string& record, Commit& commit) {
    const std::vector<std::string> parts = split(record, '\x01');
    if (parts.size() < 6 || parts[0].empty()) {
        return false;
    }
    commit = Commit();
    commit.id = parts[0];
    if (!parts[1].empty()) {
        commit.parents = split(parts[1], ' ');
    }
    commit.time = std::strtoll(parts[2].c_str(), nullptr, 10);
    commit.author = parts[3];
    commit.email = parts[4];
    commit.subject = parts[5];
    return true;
}

std::vector<Commit> parseCommits(const std::string& output) {
    std::vector<Commit> commits;
    for (std::size_t from = 0; from < output.size();) {
        std::size_t end = output.find('\0', from);
        end = end == std::string::npos ? output.size() : end;
        Commit commit;
        if (parseCommit(output.substr(from, end - from), commit)) {
            commits.push_back(std::move(commit));
        }
        from = end + 1;
    }
    return commits;
}

std::vector<Commit> inGraphOrder(std::vector<Commit> commits) {
    const CommitGraph graph(commits);
    std::vector<std::size_t> waiting(commits.size());   // children not placed yet
    std::vector<std::size_t> ready;                     // the last one is next
    for (std::size_t i = commits.size(); i-- > 0;) {
        waiting[i] = graph.children(i).size();
        if (waiting[i] == 0) {
            ready.push_back(i);
        }
    }
    std::vector<Commit> ordered;
    ordered.reserve(commits.size());
    while (!ready.empty()) {
        const std::size_t at = ready.back();
        ready.pop_back();
        for (const std::size_t parent : graph.parents(at)) {
            if (--waiting[parent] == 0) {
                ready.push_back(parent);
            }
        }
        ordered.push_back(std::move(commits[at]));
    }
    return ordered;
}

std::string mainBranchOf(const std::vector<Ref>& refs, const std::string& remoteHead) {
    const auto has = [&refs](const std::string& name) {
        return std::any_of(refs.begin(), refs.end(), [&name](const Ref& ref) { return ref.name == name && ref.kind != Ref::Kind::Tag; });
    };
    const std::size_t slash = remoteHead.find('/');
    if (slash != std::string::npos && has(remoteHead.substr(slash + 1))) {
        return remoteHead.substr(slash + 1);
    }
    for (const char* name : {"main", "master"}) {
        if (has(name)) {
            return name;
        }
    }
    if (!remoteHead.empty() && has(remoteHead)) {
        return remoteHead;
    }
    const auto current = std::find_if(refs.begin(), refs.end(), [](const Ref& ref) { return ref.current; });
    return current != refs.end() ? current->name : std::string();
}

History readHistory(Client& client, std::size_t limit) {
    History history;
    std::string remoteHead;
    // *objectname: the commit an annotated tag is on.
    for (const std::string& one : split(asked(client, {"for-each-ref", "--format=%(refname)%01%(objectname)%01%(*objectname)%01%(HEAD)%01%(symref)", "refs/heads",
                                                       "refs/remotes", "refs/tags"}), '\n')) {
        const std::vector<std::string> parts = split(one, '\x01');
        if (parts.size() < 5) {
            continue;
        }
        if (!parts[4].empty()) {
            if (startsWith(parts[4], "refs/remotes/") && (remoteHead.empty() || parts[0] == "refs/remotes/origin/HEAD")) {
                remoteHead = parts[4].substr(13);
            }
            continue;
        }
        Ref ref;
        ref.kind = startsWith(parts[0], "refs/heads/") ? Ref::Kind::Branch : startsWith(parts[0], "refs/tags/") ? Ref::Kind::Tag : Ref::Kind::RemoteBranch;
        ref.name = parts[0].substr(ref.kind == Ref::Kind::Branch ? 11 : ref.kind == Ref::Kind::Tag ? 10 : 13);
        ref.commit = parts[2].empty() ? parts[1] : parts[2];
        ref.current = parts[3] == "*";
        history.refs.push_back(std::move(ref));
    }
    history.main = mainBranchOf(history.refs, remoteHead);
    history.head = headOf(client);
    history.userEmail = firstLine(asked(client, {"config", "user.email"}));
    std::vector<std::string> args = {"log", "-z", std::string("--format=") + kCommitFormat, "--max-count=" + std::to_string(limit + 1),
                                     "--branches", "--remotes", "--tags"};
    if (!history.head.empty()) {
        args.push_back("HEAD");
    }
    args.push_back("--");
    std::vector<Commit> commits = parseCommits(asked(client, args));
    history.more = commits.size() > limit;
    if (history.more) {
        commits.resize(limit);
    }
    history.commits = inGraphOrder(std::move(commits));
    return history;
}

std::string headOf(Client& client) {
    return firstLine(asked(client, {"rev-parse", "-q", "--verify", "HEAD^{commit}"}));
}

History parseFileHistory(const std::string& output, const std::string& path) {
    History history;
    std::string name = path;   // the file's, in the commits from here on
    const std::vector<std::string> parts = split(output, '\0');
    for (std::size_t at = 0; at < parts.size();) {
        Commit commit;
        if (parts[at].empty() || parts[at][0] != '\x02' || !parseCommit(parts[at].substr(1), commit)) {
            ++at;
            continue;
        }
        std::string status;
        for (++at; at < parts.size() && (parts[at].empty() || parts[at][0] != '\x02'); ++at) {
            status += (status.empty() ? parts[at].substr(parts[at].rfind('\n') == 0 ? 1 : 0) : parts[at]) + '\0';
        }
        const std::string parent = commit.parents.empty() ? std::string() : commit.parents.front();
        std::vector<ComparedFile> files = parseNameStatus(status, parent, commit.id);
        ComparedFile file;   // a merge says nothing of what it did to it
        file.state = FileState::Modified;
        file.path = name;
        file.from = parent;
        file.to = commit.id;
        if (!files.empty()) {
            file = std::move(files.front());
        }
        name = file.oldPath.empty() ? file.path : file.oldPath;
        history.commits.push_back(std::move(commit));
        history.changes.push_back(std::move(file));
    }
    return history;
}

History readFileHistory(Client& client, const std::string& path, std::size_t limit) {
    History history = parseFileHistory(asked(client, {"--literal-pathspecs", "log", "--follow", "-z", "--name-status", "--no-ext-diff", "--no-textconv",
                                                      std::string("--format=%x02") + kCommitFormat, "--max-count=" + std::to_string(limit + 1), "HEAD", "--", path}),
                                       path);
    history.more = history.commits.size() > limit;
    if (history.more) {
        history.commits.resize(limit);
        history.changes.resize(limit);
    }
    history.head = headOf(client);
    history.userEmail = firstLine(asked(client, {"config", "user.email"}));
    return history;
}

Comparison filesOf(Client& client, const Commit& commit) {
    if (!commit.parents.empty()) {
        return compareCommits(client, commit.parents.front(), commit.id);
    }
    const Output output = client.query({"diff-tree", "--root", "-r", "--no-commit-id", "--name-status", "--no-ext-diff", "--no-textconv", "-z", commit.id});
    Comparison comparison;
    comparison.ok = output.ok();
    if (comparison.ok) {
        comparison.files = parseNameStatus(output.out, {}, commit.id);
    }
    return comparison;
}

std::string historyStamp(Client& client) {
    return asked(client, {"for-each-ref", "--format=%(refname)%(objectname)%(HEAD)%(symref)", "refs/heads", "refs/remotes", "refs/tags"}) +
           headOf(client);
}

CommitGraph::CommitGraph(const std::vector<Commit>& commits) : parents_(commits.size()), children_(commits.size()) {
    index_.reserve(commits.size());
    for (std::size_t i = 0; i < commits.size(); ++i) {
        index_.emplace(commits[i].id, i);
    }
    for (std::size_t i = 0; i < commits.size(); ++i) {
        for (const std::string& id : commits[i].parents) {
            const std::size_t parent = indexOf(id);
            // The same parent twice, or itself: only in a damaged repository.
            if (parent != kNone && parent != i && std::find(parents_[i].begin(), parents_[i].end(), parent) == parents_[i].end()) {
                parents_[i].push_back(parent);
                children_[parent].push_back(i);
            }
        }
    }
}

std::size_t CommitGraph::indexOf(const std::string& id) const {
    const auto it = index_.find(id);
    return it != index_.end() ? it->second : kNone;
}

std::vector<bool> CommitGraph::reachable(std::size_t from) const {
    std::vector<bool> found(size());
    std::vector<std::size_t> open;
    if (from < size()) {
        found[from] = true;
        open.push_back(from);
    }
    while (!open.empty()) {
        const std::size_t at = open.back();
        open.pop_back();
        for (const std::size_t parent : parents_[at]) {
            if (!found[parent]) {
                found[parent] = true;
                open.push_back(parent);
            }
        }
    }
    return found;
}

CommitGraph::Story CommitGraph::storyOf(std::size_t tip, std::size_t main) const {
    Story story;
    story.own.resize(size());
    if (tip >= size()) {
        return story;
    }
    // The commits that have the branch in them.
    std::vector<bool> having(size());
    std::vector<std::size_t> open{tip};
    having[tip] = true;
    while (!open.empty()) {
        const std::size_t at = open.back();
        open.pop_back();
        for (const std::size_t child : children_[at]) {
            if (!having[child]) {
                having[child] = true;
                open.push_back(child);
            }
        }
    }
    std::vector<bool> theirs(size());
    if (main < size() && having[main]) {
        // Down the main line, the last one that has it.
        story.into = main;
        while (!parents_[story.into].empty() && having[parents_[story.into].front()]) {
            story.into = parents_[story.into].front();
        }
        story.straight = story.into == tip;
        if (story.straight) {
            story.own[tip] = true;
            story.count = 1;
            return story;
        }
        theirs = reachable(parents_[story.into].front());
    } else if (main < size()) {
        theirs = reachable(main);
    }
    story.own = reachable(tip);
    for (std::size_t i = 0; i < size(); ++i) {
        story.own[i] = story.own[i] && !theirs[i];
        story.count += story.own[i] ? 1 : 0;
    }
    return story;
}

namespace {

struct Lane {
    bool used = false;
    bool drawn = true;           // not above the main branch's last commit
    std::size_t wanted = 0;      // the row it leads to
    std::size_t color = 0;
};

std::size_t freeLane(std::vector<Lane>& lanes, bool mainFirst) {
    for (std::size_t i = mainFirst ? 1 : 0; i < lanes.size(); ++i) {
        if (!lanes[i].used) {
            return i;
        }
    }
    lanes.emplace_back();
    return lanes.size() - 1;
}

}  // namespace

GraphLayout layOut(const CommitGraph& graph, std::size_t main, bool fold, const std::unordered_set<std::size_t>& keep) {
    GraphLayout layout;
    const std::size_t none = CommitGraph::kNone;
    const auto stands = [&](std::size_t i) {
        return !fold || graph.parents(i).size() != 1 || graph.children(i).size() != 1 || i == main || keep.count(i) != 0;
    };
    std::vector<std::size_t> rowOf(graph.size(), none);
    for (std::size_t i = 0; i < graph.size(); ++i) {
        if (rowOf[i] != none) {
            continue;
        }
        GraphRow row;
        row.merge = graph.parents(i).size() > 1;
        for (std::size_t at = i;;) {
            rowOf[at] = layout.rows.size();
            row.commits.push_back(at);
            if (stands(at) || stands(graph.parents(at).front())) {
                break;
            }
            at = graph.parents(at).front();
        }
        layout.rows.push_back(std::move(row));
    }

    const bool mainFirst = main < graph.size();
    std::vector<Lane> lanes;
    if (mainFirst) {
        lanes.push_back({true, false, rowOf[main], 0});
    }
    std::size_t colors = 1;
    for (std::size_t r = 0; r < layout.rows.size(); ++r) {
        GraphRow& row = layout.rows[r];
        const auto mine = std::find_if(lanes.begin(), lanes.end(), [r](const Lane& lane) { return lane.used && lane.wanted == r; });
        const bool isNew = mine == lanes.end();
        row.lane = isNew ? freeLane(lanes, mainFirst) : static_cast<std::size_t>(mine - lanes.begin());
        if (isNew) {
            lanes[row.lane] = {true, false, r, colors++};
        }
        row.color = lanes[row.lane].color;
        layout.lanes = layout.lanes > lanes.size() ? layout.lanes : lanes.size();
        for (std::size_t i = 0; i < lanes.size(); ++i) {
            const bool ends = lanes[i].used && lanes[i].wanted == r;
            if (lanes[i].used && lanes[i].drawn) {
                row.above.push_back({i, ends ? row.lane : i, lanes[i].color});
            }
            lanes[i].used = lanes[i].used && !ends;
        }
        for (std::size_t i = 0; i < lanes.size(); ++i) {
            if (lanes[i].used && lanes[i].drawn) {
                row.below.push_back({i, i, lanes[i].color});
            }
        }
        const std::vector<std::size_t>& parents = graph.parents(row.commits.back());
        for (std::size_t n = 0; n < parents.size(); ++n) {
            const std::size_t wanted = rowOf[parents[n]];
            std::size_t to = row.lane;
            if (n == 0) {
                lanes[to] = {true, true, wanted, row.color};
            } else {
                const auto there = std::find_if(lanes.begin(), lanes.end(), [wanted](const Lane& lane) { return lane.used && lane.wanted == wanted; });
                if (there != lanes.end()) {
                    to = static_cast<std::size_t>(there - lanes.begin());
                    there->drawn = true;
                } else {
                    to = freeLane(lanes, mainFirst);
                    lanes[to] = {true, true, wanted, colors++};
                }
            }
            row.below.push_back({row.lane, to, lanes[to].color});
        }
        layout.lanes = layout.lanes > lanes.size() ? layout.lanes : lanes.size();
        while (lanes.size() > (mainFirst ? 1u : 0u) && !lanes.back().used) {
            lanes.pop_back();
        }
    }
    return layout;
}

}  // namespace git
