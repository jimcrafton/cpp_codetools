#include <git/conflicts.h>

#include <git/alignment.h>
#include <git/client.h>

#include <algorithm>
#include <cwctype>
#include <iterator>
#include <optional>
#include <stdexcept>

namespace git {

namespace {

constexpr std::size_t kMarker = 7;               // characters; longer ones are a conflict inside a base
constexpr std::size_t kMostCompared = 3000;      // lines of both sides
constexpr std::size_t kLongestCompared = 2000;   // characters in a line
constexpr std::size_t kTellingCharacters = 4;    // letters and digits; "}" and "else" are alike everywhere
constexpr std::size_t kShortId = 8;

// The line is seven of `c`, alone or with a label.
bool isMarker(const std::wstring& line, wchar_t c, std::wstring* label = nullptr) {
    if (line.size() < kMarker || line.find_first_not_of(c) < kMarker || (line.size() > kMarker && line[kMarker] != L' ')) {
        return false;
    }
    if (label != nullptr) {
        *label = line.size() > kMarker ? line.substr(kMarker + 1) : std::wstring();
    }
    return true;
}

bool isTelling(const std::wstring& line) {
    return static_cast<std::size_t>(std::count_if(line.begin(), line.end(), [](wchar_t c) { return std::iswalnum(c) != 0; })) > kTellingCharacters;
}

std::vector<std::pair<std::size_t, std::size_t>> linesIn(const std::wstring& text) {
    std::vector<std::pair<std::size_t, std::size_t>> lines;   // offset, length without the end
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = text.find(L'\n', at);
        end = end == std::wstring::npos ? text.size() : end;
        const std::size_t length = end > at && text[end - 1] == L'\r' ? end - at - 1 : end - at;
        lines.push_back({at, length});
        at = end + 1;
    }
    return lines;
}

std::string firstLine(const std::string& text) {
    return text.substr(0, text.find_first_of("\r\n"));
}

bool isId(const std::string& text) {
    return text.size() >= 40 && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string answer(Client& client, const std::vector<std::string>& args) {
    const Output output = client.query(args);
    return output.ok() ? firstLine(output.out) : std::string();
}

std::string subjectOf(Client& client, const std::string& commit) {
    return answer(client, {"log", "-1", "--format=%s", commit, "--"});
}

// The branch whose last commit it is, else its short id.
std::string nameOf(Client& client, const std::string& id) {
    const std::string branch = answer(client, {"for-each-ref", "--count=1", "--format=%(refname:short)", "--points-at=" + id, "refs/heads", "refs/remotes"});
    return branch.empty() ? id.substr(0, kShortId) : branch;
}

std::string withoutComments(const std::string& message) {
    std::string out;
    for (const std::string& line : linesWithEnds(message)) {
        if (line.front() != '#') {
            out += line;
        }
    }
    const std::size_t end = out.find_last_not_of(" \t\r\n");
    return end == std::string::npos ? std::string() : out.substr(0, end + 1);
}

}  // namespace

std::vector<Conflict> findConflicts(const std::wstring& text) {
    enum class In { Text, Mine, Base, Theirs };
    std::vector<Conflict> found;
    if (text.find(L"<<<<<<<") == std::wstring::npos) {
        return found;
    }
    const auto lines = linesIn(text);
    const auto startOf = [&](std::size_t line) { return line < lines.size() ? lines[line].first : text.size(); };
    const auto part = [&](std::size_t from, std::size_t to) { return Conflict::Part{startOf(from), startOf(to) - startOf(from), from, to - from}; };
    In in = In::Text;
    Conflict now;
    std::size_t from = 0;   // the first line of the side it is in
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::wstring line = text.substr(lines[i].first, lines[i].second);
        std::wstring label;
        if (isMarker(line, L'<', &label)) {
            now = Conflict();   // one that began before has no end
            now.firstLine = i;
            now.offset = lines[i].first;
            now.mineLabel = label;
            in = In::Mine;
            from = i + 1;
        } else if (in == In::Mine && isMarker(line, L'|')) {
            now.mine = part(from, i);
            now.hasBase = true;
            in = In::Base;
            from = i + 1;
        } else if ((in == In::Mine || in == In::Base) && line.size() == kMarker && isMarker(line, L'=')) {
            (in == In::Mine ? now.mine : now.base) = part(from, i);
            in = In::Theirs;
            from = i + 1;
        } else if (in == In::Theirs && line.size() == kMarker && isMarker(line, L'=')) {
            now.unclear = true;
        } else if (in == In::Theirs && isMarker(line, L'>', &label)) {
            now.theirs = part(from, i);
            now.theirsLabel = label;
            now.lastLine = i;
            now.length = startOf(i + 1) - now.offset;
            found.push_back(now);
            in = In::Text;
        }
    }
    return found;
}

bool hasConflicts(const std::string& bytes) {
    std::wstring text;
    return bytes.find("<<<<<<<") != std::string::npos && textOf(bytes, text) && !findConflicts(text).empty();
}

void compareSides(const std::wstring& text, Conflict& conflict) {
    conflict.words.clear();
    conflict.alike = false;
    if (conflict.unclear || conflict.mine.lines + conflict.theirs.lines > kMostCompared) {
        return;
    }
    const std::wstring mine = text.substr(conflict.mine.offset, conflict.mine.length);
    const std::wstring theirs = text.substr(conflict.theirs.offset, conflict.theirs.length);
    const auto mineLines = linesIn(mine);
    const auto theirLines = linesIn(theirs);
    for (const AlignedLine& line : align(mine, theirs).lines) {
        if (line.kind == AlignedLine::Kind::Removed || line.kind == AlignedLine::Kind::Added || line.oldLine >= mineLines.size() ||
            line.newLine >= theirLines.size()) {
            continue;
        }
        const auto& [oldAt, oldLength] = mineLines[line.oldLine];
        const auto& [newAt, newLength] = theirLines[line.newLine];
        const std::wstring before = mine.substr(oldAt, oldLength);
        const std::wstring after = theirs.substr(newAt, newLength);
        conflict.alike = conflict.alike || (isTelling(before) && isTelling(after));
        if (line.kind != AlignedLine::Kind::Modified || oldLength > kLongestCompared || newLength > kLongestCompared) {
            continue;
        }
        const WordChanges changed = wordChanges(before, after);
        for (const auto& [at, length] : changed.before) {
            conflict.words.push_back({conflict.mine.offset + oldAt + at, length});
        }
        for (const auto& [at, length] : changed.after) {
            conflict.words.push_back({conflict.theirs.offset + newAt + at, length});
        }
    }
    std::sort(conflict.words.begin(), conflict.words.end());
}

Replacement keep(const std::wstring& text, const Conflict& conflict, Keep what) {
    if (conflict.unclear || conflict.offset + conflict.length > text.size()) {
        throw std::runtime_error("git::keep: not a conflict of this text that can be settled");
    }
    Replacement out;
    out.offset = conflict.offset;
    out.length = conflict.length;
    if (what != Keep::Theirs) {
        out.text += text.substr(conflict.mine.offset, conflict.mine.length);
    }
    if (what != Keep::Mine) {
        out.text += text.substr(conflict.theirs.offset, conflict.theirs.length);
    }
    return out;
}

MergeState readMergeState(Client& client, const std::string& branch) {
    MergeState state;
    // All at once: on a host each call is a trip.
    const std::vector<std::string> names = {"rebase-merge/onto", "rebase-merge/head-name", "rebase-apply/onto", "rebase-apply/head-name", "REBASE_HEAD",
                                            "MERGE_HEAD", "CHERRY_PICK_HEAD", "REVERT_HEAD", "MERGE_MSG"};
    const std::vector<std::optional<std::string>> files = client.stateFiles(names);
    const auto stateFile = [&](const std::string& name) {
        const auto& file = files[static_cast<std::size_t>(std::find(names.begin(), names.end(), name) - names.begin())];
        return file ? *file : std::string();
    };
    for (const std::string folder : {"rebase-merge", "rebase-apply"}) {
        const std::string onto = firstLine(stateFile(folder + "/onto"));
        if (!isId(onto)) {
            continue;
        }
        const std::string prefix = "refs/heads/";
        const std::string name = firstLine(stateFile(folder + "/head-name"));
        const std::string at = firstLine(stateFile("REBASE_HEAD"));
        state.kind = MergeState::Kind::Rebase;
        state.mine = nameOf(client, onto);
        state.mineSubject = subjectOf(client, onto);
        state.theirs = name.compare(0, prefix.size(), prefix) == 0 ? name.substr(prefix.size()) : isId(at) ? at.substr(0, kShortId) : std::string();
        state.theirsSubject = isId(at) ? subjectOf(client, at) : std::string();
        return state;
    }
    const std::pair<const char*, MergeState::Kind> heads[] = {{"MERGE_HEAD", MergeState::Kind::Merge},
                                                              {"CHERRY_PICK_HEAD", MergeState::Kind::CherryPick},
                                                              {"REVERT_HEAD", MergeState::Kind::Revert}};
    for (const auto& [file, kind] : heads) {
        const std::string id = firstLine(stateFile(file));
        if (!isId(id)) {
            continue;
        }
        state.kind = kind;
        state.mine = branch.empty() ? "HEAD" : branch;
        state.mineSubject = subjectOf(client, "HEAD");
        state.theirs = kind == MergeState::Kind::Merge ? nameOf(client, id) : (kind == MergeState::Kind::Revert ? "without " : "") + id.substr(0, kShortId);
        state.theirsSubject = subjectOf(client, id);
        state.message = withoutComments(stateFile("MERGE_MSG"));
        return state;
    }
    return state;
}

}  // namespace git
