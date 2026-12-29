#include <git/repository.h>

#include <git/history.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <unordered_map>

namespace git {

namespace {

constexpr std::size_t kMaxCompared = 20000;   // commits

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

std::vector<std::string> linesOf(const std::string& text) {
    std::vector<std::string> lines = split(text, '\n');
    lines.erase(std::remove(lines.begin(), lines.end(), std::string()), lines.end());
    return lines;
}

std::string asked(Client& client, const std::vector<std::string>& args) {
    const Output output = client.query(args);
    return output.ok() ? output.out : std::string();
}

std::string line(Client& client, const std::vector<std::string>& args) {
    const std::vector<std::string> lines = linesOf(asked(client, args));
    return lines.empty() ? std::string() : lines.front();
}

std::int64_t number(const std::string& text) {
    return std::strtoll(text.c_str(), nullptr, 10);
}

// "ahead 2, behind 1" in [ahead 2, behind 1].
std::size_t countAfter(const std::string& track, const char* word) {
    const std::size_t at = track.find(word);
    return at == std::string::npos ? 0 : static_cast<std::size_t>(number(track.substr(at + std::char_traits<char>::length(word))));
}

bool startsWith(const std::string& text, const char* start) {
    return text.rfind(start, 0) == 0;
}

bool isHostChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
}

// An address taken apart; a host only for http, https, ssh and git ones, and for user@host:path.
struct Address {
    std::string scheme;   // "ssh" for user@host:path too
    std::string host;
    std::string port;
    std::string path;     // no slash in front
};

Address addressOf(const std::string& url) {
    Address address;
    std::string rest;
    const std::size_t scheme = url.find("://");
    if (scheme != std::string::npos) {
        address.scheme = url.substr(0, scheme);
        std::transform(address.scheme.begin(), address.scheme.end(), address.scheme.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });
        if (address.scheme != "http" && address.scheme != "https" && address.scheme != "ssh" && address.scheme != "git") {
            return {};
        }
        rest = url.substr(scheme + 3);
        const std::size_t slash = rest.find('/');
        address.path = slash == std::string::npos ? std::string() : rest.substr(slash + 1);
        rest = rest.substr(0, slash);
        rest = rest.substr(rest.rfind('@') + 1);   // npos + 1: all of it
        const std::size_t colon = rest.find(':');
        address.port = colon == std::string::npos ? std::string() : rest.substr(colon + 1);
        address.host = rest.substr(0, colon);
    } else {
        // user@host:path; "C:\repo" and "../repo" are folders.
        const std::size_t colon = url.find(':');
        if (colon == std::string::npos || colon < 2 || url.find_first_of("/\\") < colon) {
            return {};
        }
        address.scheme = "ssh";
        address.path = url.substr(colon + 1);
        address.host = url.substr(0, colon);
        address.host = address.host.substr(address.host.rfind('@') + 1);
    }
    if (address.host.empty() || address.host[0] == '-' || !std::all_of(address.host.begin(), address.host.end(), isHostChar)) {
        return {};
    }
    return address;
}

bool isPlainPath(const std::string& path) {
    return !path.empty() && path[0] != '/' && path[0] != '-' &&
           std::all_of(path.begin(), path.end(), [](char c) { return isHostChar(c) || c == '/' || c == '_' || c == '~' || c == '+'; });
}

FileState stateOf(char letter) {
    switch (letter) {
    case 'A':
    case 'C':
        return FileState::Added;
    case 'D':
        return FileState::Deleted;
    case 'R':
        return FileState::Renamed;
    default:
        return FileState::Modified;
    }
}

}  // namespace

const Branch* RepositoryInfo::currentBranch() const {
    const auto it = std::find_if(branches.begin(), branches.end(), [](const Branch& branch) { return branch.current; });
    return it != branches.end() ? &*it : nullptr;
}

std::string withoutPassword(const std::string& url) {
    const std::size_t scheme = url.find("://");
    if (scheme == std::string::npos) {
        return url;
    }
    const std::size_t start = scheme + 3;
    const std::size_t end = url.find('/', start);
    const std::size_t at = url.rfind('@', end);
    if (at == std::string::npos || at < start || (end != std::string::npos && at > end)) {
        return url;
    }
    const std::string user = url.substr(start, at - start);
    const std::size_t colon = user.find(':');
    // A token is often put where the name goes, so over http nothing of it is kept.
    const bool web = startsWith(url, "http");
    return url.substr(0, start) + (web ? std::string() : user.substr(0, colon) + "@") + url.substr(at + 1);
}

std::string hostOf(const std::string& url) {
    return addressOf(url).host;
}

bool isSsh(const std::string& url) {
    return addressOf(url).scheme == "ssh";
}

std::string sshAddress(const std::string& url) {
    const Address address = addressOf(url);
    if (address.host.empty() || address.scheme == "ssh" || !address.port.empty() || !isPlainPath(address.path)) {
        return {};
    }
    if (address.host == "dev.azure.com") {   // <organization>/<project>/_git/<repository>
        const std::size_t mark = address.path.find("/_git/");
        return mark == std::string::npos ? std::string() : "git@ssh.dev.azure.com:v3/" + address.path.substr(0, mark) + address.path.substr(mark + 5);
    }
    if (address.host == "bitbucket.org") {
        return "git@ssh.bitbucket.org:" + address.path;
    }
    return "git@" + address.host + ":" + address.path;
}

std::string webAddress(const std::string& url) {
    const Address address = addressOf(url);
    if (address.host.empty() || address.scheme == "git" || (!address.port.empty() && address.scheme != "ssh") || !isPlainPath(address.path)) {
        return {};
    }
    std::string path = address.path;
    if (path.size() > 4 && path.compare(path.size() - 4, 4, ".git") == 0) {
        path.resize(path.size() - 4);
    }
    if (address.host == "ssh.dev.azure.com") {   // v3/<organization>/<project>/<repository>
        const std::size_t repository = path.rfind('/');
        return startsWith(path, "v3/") && repository > 3 ? "https://dev.azure.com/" + path.substr(3, repository - 3) + "/_git" + path.substr(repository) : std::string();
    }
    return "https://" + (address.host == "ssh.bitbucket.org" ? "bitbucket.org" : address.host) + "/" + path;
}

bool isPlainName(const std::string& name) {
    return !name.empty() && name[0] != '-' && name.find_first_of("\r\n\t") == std::string::npos && name.find('\0') == std::string::npos;
}

std::vector<Branch> parseBranches(const std::string& output) {
    std::vector<Branch> found[2];
    for (const std::string& one : linesOf(output)) {
        const std::vector<std::string> parts = split(one, '\x01');
        if (parts.size() < 8 || !parts[2].empty()) {   // [2]: origin/HEAD is another name for a branch
            continue;
        }
        Branch branch;
        branch.remote = startsWith(parts[0], "refs/remotes/");
        branch.name = parts[0].substr(std::string(branch.remote ? "refs/remotes/" : "refs/heads/").size());
        branch.current = parts[1] == "*";
        branch.upstream = parts[3];
        branch.gone = parts[4] == "[gone]";
        branch.ahead = countAfter(parts[4], "ahead ");
        branch.behind = countAfter(parts[4], "behind ");
        branch.commit = parts[5];
        branch.time = number(parts[6]);
        branch.subject = parts[7];
        found[branch.remote ? 1 : 0].push_back(std::move(branch));
    }
    found[0].insert(found[0].end(), found[1].begin(), found[1].end());
    return std::move(found[0]);
}

std::vector<Worktree> parseWorktrees(const std::string& output) {
    std::vector<Worktree> found;
    for (const std::string& one : linesOf(output)) {
        if (startsWith(one, "worktree ")) {
            found.push_back({one.substr(9)});
            found.back().main = found.size() == 1;
        } else if (found.empty()) {
            continue;
        } else if (startsWith(one, "branch refs/heads/")) {
            found.back().branch = one.substr(18);
        } else if (startsWith(one, "locked")) {
            found.back().locked = true;
        } else if (startsWith(one, "prunable")) {
            found.back().prunable = true;
        }
    }
    return found;
}

// Remotes and who commits, in one call: scope, key and value; what is set last counts.
static void readConfig(Client& client, RepositoryInfo& info) {
    const std::vector<std::string> parts =
        split(asked(client, {"config", "-z", "--show-scope", "--get-regexp", "^(remote\\..*\\.url|user\\.(name|email))$"}), '\0');
    for (std::size_t at = 0; at + 1 < parts.size(); at += 2) {
        const bool own = parts[at] == "local" || parts[at] == "worktree";
        const std::size_t end = parts[at + 1].find('\n');
        const std::string key = parts[at + 1].substr(0, end);
        const std::string value = end == std::string::npos ? std::string() : parts[at + 1].substr(end + 1);
        if (key == "user.name") {
            info.userName = value;
            info.ownName = own;
        } else if (key == "user.email") {
            info.userEmail = value;
            info.ownEmail = own;
        } else {
            const std::string name = key.substr(7, key.size() - 11);   // remote.<name>.url
            // One with several addresses is read from the first.
            if (std::none_of(info.remotes.begin(), info.remotes.end(), [&name](const Remote& remote) { return remote.name == name; })) {
                info.remotes.push_back({name, withoutPassword(value)});
            }
        }
    }
}

// How each branch stands against the main one.
static void compareWithMain(Client& client, RepositoryInfo& info, const RepositoryInfo* before) {
    const auto same = [](const Branch& a, const Branch& b) { return a.name == b.name && a.remote == b.remote && a.commit == b.commit; };
    const auto find = [&same](const std::vector<Branch>& all, const Branch& one) {
        return std::find_if(all.begin(), all.end(), [&](const Branch& other) { return same(other, one); });
    };
    if (before != nullptr && before->branches.size() == info.branches.size() &&
        std::all_of(info.branches.begin(), info.branches.end(), [&](const Branch& one) { return find(before->branches, one) != before->branches.end(); })) {
        info.main = before->main;
        for (Branch& branch : info.branches) {
            const Branch& was = *find(before->branches, branch);
            branch.notInMain = was.notInMain;
            branch.inMain = was.inMain;
            branch.inMainSince = was.inMainSince;
        }
        return;
    }
    const History history = readHistory(client, kMaxCompared);
    info.main = history.main;
    const Ref* main = history.refNamed(history.main);
    if (main == nullptr) {
        return;
    }
    const CommitGraph graph(history.commits);
    const std::size_t top = graph.indexOf(main->commit);
    std::unordered_map<std::string, std::size_t> ahead;   // by commit, when not all of the history was read
    if (history.more) {
        for (const std::string& one : linesOf(asked(client, {"for-each-ref", "--format=%(objectname) %(ahead-behind:" + main->commit + ")", "refs/heads", "refs/remotes"}))) {
            const std::vector<std::string> parts = split(one, ' ');
            if (parts.size() == 3) {
                ahead[parts[0]] = static_cast<std::size_t>(number(parts[1]));
            }
        }
    }
    for (Branch& branch : info.branches) {
        const std::size_t tip = graph.indexOf(branch.commit);
        if (branch.commit == main->commit) {
            branch.inMain = true;
        } else if (tip != CommitGraph::kNone && top != CommitGraph::kNone && !history.more) {
            const CommitGraph::Story story = graph.storyOf(tip, top);
            branch.inMain = story.into != CommitGraph::kNone;
            branch.notInMain = branch.inMain ? 0 : story.count;
            branch.inMainSince = branch.inMain && !story.straight ? history.commits[story.into].time : 0;
        } else {
            // Git before 2.41 has no ahead-behind: a call for each.
            const auto counted = ahead.find(branch.commit);
            branch.notInMain = counted != ahead.end() ? counted->second
                                                      : static_cast<std::size_t>(number(line(client, {"rev-list", "--count", branch.commit, "^" + main->commit, "--"})));
            branch.inMain = branch.notInMain == 0;
        }
    }
}

RepositoryInfo readRepository(Client& client, const RepositoryInfo* before) {
    RepositoryInfo info;
    info.branches = parseBranches(asked(client, {"for-each-ref", "--sort=-committerdate",
                                                 "--format=%(refname)%01%(HEAD)%01%(symref)%01%(upstream:short)%01%(upstream:track)%01%(objectname)%01"
                                                 "%(committerdate:unix)%01%(contents:subject)",
                                                 "refs/heads", "refs/remotes"}));
    compareWithMain(client, info, before);
    readConfig(client, info);
    for (const std::string& one : split(asked(client, {"log", "-g", "-z", "--format=%H%x01%ct%x01%gs", "refs/stash", "--"}), '\0')) {
        const std::vector<std::string> parts = split(one, '\x01');
        if (parts.size() == 3) {
            info.stashes.push_back({parts[0], parts[2], number(parts[1])});
        }
    }
    for (const std::string& one : linesOf(asked(client, {"for-each-ref", "--sort=-creatordate", "--format=%(refname)%01%(objectname)%01%(creatordate:unix)",
                                                         "refs/tags"}))) {
        const std::vector<std::string> parts = split(one, '\x01');
        if (parts.size() == 3) {
            info.tags.push_back({parts[0].substr(10), parts[1], number(parts[2])});
        }
    }
    info.worktrees = parseWorktrees(asked(client, {"worktree", "list", "--porcelain"}));
    std::error_code ec;
    info.merging = std::filesystem::exists(client.repository().gitDir / "MERGE_HEAD", ec);
    return info;
}

std::vector<ComparedFile> parseNameStatus(const std::string& output, const std::string& from, const std::string& to) {
    std::vector<ComparedFile> files;
    const std::vector<std::string> parts = split(output, '\0');
    for (std::size_t at = 0; at + 1 < parts.size() && !parts[at].empty();) {
        ComparedFile file;
        const char letter = parts[at][0];
        file.state = stateOf(letter);
        const bool two = letter == 'R' || letter == 'C';
        if (two && at + 2 >= parts.size()) {
            break;
        }
        file.path = parts[at + (two ? 2 : 1)];
        file.oldPath = letter == 'R' ? parts[at + 1] : std::string();
        file.from = file.state == FileState::Added ? std::string() : from;
        file.to = file.state == FileState::Deleted ? std::string() : to;
        files.push_back(std::move(file));
        at += two ? 3 : 2;
    }
    return files;
}

Comparison compareCommits(Client& client, const std::string& from, const std::string& to) {
    std::vector<std::string> args = diffArguments();
    args.insert(args.end(), {"--name-status", "--find-renames", "-z", "--end-of-options", from, to, "--"});
    const Output output = client.query(args);
    Comparison comparison;
    comparison.ok = output.ok();
    if (comparison.ok) {
        comparison.files = parseNameStatus(output.out, from, to);
    }
    return comparison;
}

Comparison compareBranches(Client& client, const std::string& base, const std::string& branch) {
    // As commits: they stay what they are while the tabs are open.
    const std::string tip = line(client, {"rev-parse", "-q", "--verify", "--end-of-options", branch + "^{commit}"});
    const std::string parted = tip.empty() ? std::string() : line(client, {"merge-base", "--end-of-options", base, tip});
    return parted.empty() ? Comparison() : compareCommits(client, parted, tip);
}

Comparison compareStash(Client& client, const std::string& commit) {
    const std::string base = line(client, {"rev-parse", "-q", "--verify", "--end-of-options", commit + "^1"});
    if (base.empty()) {
        return {};
    }
    Comparison comparison = compareCommits(client, base, commit);
    // Untracked files are in a third parent.
    const std::string untracked = line(client, {"rev-parse", "-q", "--verify", "--end-of-options", commit + "^3"});
    if (!untracked.empty()) {
        for (const std::string& path : split(asked(client, {"ls-tree", "-r", "-z", "--name-only", untracked}), '\0')) {
            if (!path.empty()) {
                comparison.files.push_back({path, {}, FileState::Untracked, {}, untracked});
            }
        }
    }
    return comparison;
}

}  // namespace git
