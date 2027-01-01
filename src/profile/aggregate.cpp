#include <profile/aggregate.h>

#include <algorithm>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace profile {

namespace {

constexpr std::size_t kLookEvery = 1u << 16;   // samples or nodes between two looks at `cancelled`

bool stopped(const std::atomic<bool>* cancelled) {
    return cancelled != nullptr && cancelled->load(std::memory_order_relaxed);
}

bool stopped(const std::atomic<bool>* cancelled, std::size_t at) {
    return at % kLookEvery == 0 && stopped(cancelled);
}

std::uint64_t pairOf(std::uint32_t first, std::uint32_t second) {
    return static_cast<std::uint64_t>(first) << 32 | second;
}

// By function: it has a source file that is not the system's.
std::vector<bool> ownFunctions(const Profile& profile) {
    std::vector<bool> ownFile(profile.files.size());
    for (std::size_t i = 0; i < ownFile.size(); ++i) {
        ownFile[i] = !isSystemSource(profile.files[i].path);
    }
    std::vector<bool> own(profile.functions.size());
    for (const Profile::Frame& frame : profile.frames) {
        if (frame.file != Profile::kNone && ownFile[frame.file]) {
            own[frame.function] = true;
        }
    }
    return own;
}

// The hottest line of each function, into its row.
void addLines(const Profile& profile, const std::vector<std::size_t>& byFrame, std::vector<FunctionRow>& rows) {
    using Line = std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::size_t>;   // function, file, line, samples
    std::vector<Line> lines;
    for (std::size_t i = 0; i < byFrame.size(); ++i) {
        const Profile::Frame& frame = profile.frames[i];
        if (byFrame[i] != 0 && frame.line != 0) {
            lines.emplace_back(frame.function, frame.file, frame.line, byFrame[i]);
        }
    }
    std::sort(lines.begin(), lines.end());
    std::vector<std::size_t> most(rows.size(), 0);
    for (std::size_t i = 0; i < lines.size();) {
        const auto [function, file, line, first] = lines[i];
        std::size_t count = 0;
        for (; i < lines.size() && std::get<0>(lines[i]) == function && std::get<1>(lines[i]) == file && std::get<2>(lines[i]) == line; ++i) {
            count += std::get<3>(lines[i]);
        }
        if (count > most[function]) {
            most[function] = count;
            rows[function].file = file;
            rows[function].line = line;
        }
    }
}

// `functions` taken as one.
std::vector<Relation> relations(const CallTree& tree, const Totals& totals, const std::vector<std::uint32_t>& functions, bool callers) {
    const std::vector<CallTree::Node>& nodes = tree.nodes();
    const auto among = [&functions](std::uint32_t function) { return std::find(functions.begin(), functions.end(), function) != functions.end(); };
    // The same one called, or was called by, one of them further up already.
    const auto before = [&](std::uint32_t node) {
        const std::uint32_t other = callers ? nodes[nodes[node].caller].function : nodes[node].function;
        for (std::uint32_t at = nodes[node].caller; nodes[at].caller != Profile::kNone; at = nodes[at].caller) {
            const std::uint32_t caller = nodes[nodes[at].caller].function;
            if (callers ? caller == other && among(nodes[at].function) : nodes[at].function == other && among(caller)) {
                return true;
            }
        }
        return false;
    };
    std::unordered_map<std::uint32_t, std::size_t> samples;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const CallTree::Node& node = nodes[i];
        if (node.caller == Profile::kNone || totals.total[i] == 0) {
            continue;
        }
        const std::uint32_t caller = nodes[node.caller].function;
        if (!among(callers ? node.function : caller) || ((node.again || functions.size() > 1) && before(static_cast<std::uint32_t>(i)))) {
            continue;
        }
        samples[callers ? caller : node.function] += totals.total[i];
    }
    std::vector<Relation> made;
    made.reserve(samples.size());
    for (const auto& [other, count] : samples) {
        made.push_back({other, count});
    }
    std::sort(made.begin(), made.end(), [](const Relation& a, const Relation& b) { return std::tie(b.samples, a.function) < std::tie(a.samples, b.function); });
    return made;
}

// The samples of a selection, by the profile's nodes they are in. nullopt: cancelled.
struct NodeCounts {
    std::size_t samples = 0;
    std::vector<std::size_t> byNode;
};

std::optional<NodeCounts> countNodes(const Profile& profile, const Selection& selection, const std::atomic<bool>* cancelled) {
    const auto before = [](const Profile::Sample& sample, std::uint64_t time) { return sample.timeNs < time; };
    const auto first = std::lower_bound(profile.samples.begin(), profile.samples.end(), selection.fromNs, before);
    const auto last = selection.toNs <= selection.fromNs ? first : std::lower_bound(first, profile.samples.end(), selection.toNs, before);
    std::vector<std::uint32_t> threads = selection.threads;
    std::sort(threads.begin(), threads.end());
    NodeCounts counts;
    counts.byNode.assign(profile.nodes.size(), 0);
    for (auto sample = first; sample != last; ++sample) {
        if (stopped(cancelled, static_cast<std::size_t>(sample - first))) {
            return std::nullopt;
        }
        if (threads.empty() || std::binary_search(threads.begin(), threads.end(), sample->tid)) {
            ++counts.byNode[sample->node];
            ++counts.samples;
        }
    }
    return counts;
}

} // namespace

bool isSystemSource(const std::string& path) {
    std::string lower = path;
    for (char& c : lower) {
        c = c == '/' ? '\\' : c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    // The last three are Microsoft's own folders, as the PDBs of its static libraries name them.
    for (const char* part : {"\\microsoft visual studio\\", "\\windows kits\\", "\\src\\vctools\\", "minkernel\\", "onecore\\"}) {
        if (lower.find(part) != std::string::npos) {
            return true;
        }
    }
    return false;
}

CallTree::CallTree(const Profile& profile, const Options& options, const std::atomic<bool>* cancelled) {
    std::vector<bool> own;
    if (options.hideSystem) {
        own = ownFunctions(profile);
        hidesSystem_ = std::find(own.begin(), own.end(), true) != own.end();
    }
    places_.reserve(profile.nodes.size());
    std::unordered_map<std::uint64_t, std::uint32_t> ids;   // by caller and function
    ids.reserve(profile.nodes.size());
    for (std::size_t i = 0; i < profile.nodes.size(); ++i) {
        if (stopped(cancelled, i)) {
            nodes_.clear();
            places_.clear();
            return;
        }
        const Profile::Node& node = profile.nodes[i];
        const Profile::Frame& frame = profile.frames[node.frame];
        Place place = node.caller == Profile::kNone ? Place{} : places_[node.caller];
        if (!frame.inlined || options.inlined) {
            const bool hidden = hidesSystem_ && !own[frame.function];
            if (!hidden || place.node == Profile::kNone) {
                const std::uint32_t function = hidden ? Profile::kNone : frame.function;
                // Nothing is below hidden code: what it calls has no caller then.
                const std::uint32_t caller = place.node == Profile::kNone || nodes_[place.node].function == Profile::kNone ? Profile::kNone : place.node;
                const auto [found, added] = ids.try_emplace(pairOf(caller, function), static_cast<std::uint32_t>(nodes_.size()));
                if (added) {
                    Node made{caller, function, false};
                    for (std::uint32_t at = caller; at != Profile::kNone && !made.again; at = nodes_[at].caller) {
                        made.again = nodes_[at].function == function;
                    }
                    nodes_.push_back(made);
                }
                place = {found->second, hidden ? Profile::kNone : node.frame};
            }
        }
        places_.push_back(place);
    }
}

std::optional<Totals> aggregate(const Profile& profile, const CallTree& tree, const Selection& selection, const std::atomic<bool>* cancelled) {
    const std::optional<NodeCounts> counts = countNodes(profile, selection, cancelled);
    if (!counts) {
        return std::nullopt;
    }
    const std::vector<std::size_t>& byNode = counts->byNode;
    Totals totals;
    totals.samples = counts->samples;

    const std::vector<CallTree::Node>& nodes = tree.nodes();
    const std::vector<CallTree::Place>& places = tree.places();
    totals.own.assign(nodes.size(), 0);
    std::vector<std::size_t> byFrame(profile.frames.size(), 0);
    for (std::size_t i = 0; i < places.size(); ++i) {
        if (byNode[i] != 0 && places[i].node != Profile::kNone) {
            totals.own[places[i].node] += byNode[i];
            if (places[i].frame != Profile::kNone) {
                byFrame[places[i].frame] += byNode[i];
            }
        }
    }
    totals.total = totals.own;
    for (std::size_t i = nodes.size(); i-- > 0;) {
        if (nodes[i].caller != Profile::kNone) {
            totals.total[nodes[i].caller] += totals.total[i];   // callers are earlier
        }
    }
    if (stopped(cancelled)) {
        return std::nullopt;
    }

    std::vector<FunctionRow>& rows = totals.functions;
    rows.resize(profile.functions.size() + 1);   // the last: hidden system code
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].function = i + 1 == rows.size() ? Profile::kNone : static_cast<std::uint32_t>(i);
    }
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        FunctionRow& row = nodes[i].function == Profile::kNone ? rows.back() : rows[nodes[i].function];
        row.own += totals.own[i];
        row.total += nodes[i].again ? 0 : totals.total[i];
    }
    addLines(profile, byFrame, rows);
    rows.erase(std::remove_if(rows.begin(), rows.end(), [](const FunctionRow& row) { return row.total == 0; }), rows.end());
    static const std::string none;
    const auto name = [&](const FunctionRow& row) -> const std::string& { return row.function == Profile::kNone ? none : profile.functions[row.function].name; };
    const auto module = [&](const FunctionRow& row) -> const std::string& {
        return row.function == Profile::kNone ? none : profile.modules[profile.functions[row.function].module];
    };
    std::sort(rows.begin(), rows.end(), [&](const FunctionRow& a, const FunctionRow& b) {
        return std::tie(b.own, b.total, module(a), name(a)) < std::tie(a.own, a.total, module(b), name(b));
    });
    return totals;
}

std::optional<std::vector<GroupSamples>> samplesOf(const Profile& profile, const CallTree& tree, const Selection& selection, const std::vector<std::uint32_t>& groupOf,
                                                   std::size_t groups, const std::atomic<bool>* cancelled) {
    std::optional<NodeCounts> counts = countNodes(profile, selection, cancelled);
    if (!counts) {
        return std::nullopt;
    }
    const std::vector<Profile::Node>& nodes = profile.nodes;
    const std::vector<CallTree::Place>& places = tree.places();
    std::vector<GroupSamples> made(groups);
    std::vector<std::size_t>& samples = counts->byNode;
    for (std::size_t i = 0; i < places.size(); ++i) {
        if (samples[i] != 0 && places[i].frame != Profile::kNone && groupOf[places[i].frame] != Profile::kNone) {
            made[groupOf[places[i].frame]].own += samples[i];
        }
    }
    for (std::size_t i = nodes.size(); i-- > 0;) {
        if (nodes[i].caller != Profile::kNone) {
            samples[nodes[i].caller] += samples[i];   // from here on with everything below
        }
    }
    // A node's group when the tree shows its frame: one that is left out has the place of its caller.
    const auto groupAt = [&](std::uint32_t node) { return places[node].frame == nodes[node].frame ? groupOf[nodes[node].frame] : Profile::kNone; };
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (stopped(cancelled, i)) {
            return std::nullopt;
        }
        const std::uint32_t group = samples[i] == 0 ? Profile::kNone : groupAt(static_cast<std::uint32_t>(i));
        if (group == Profile::kNone) {
            continue;
        }
        std::uint32_t at = nodes[i].caller;
        while (at != Profile::kNone && groupAt(at) != group) {
            at = nodes[at].caller;
        }
        if (at == Profile::kNone) {
            made[group].total += samples[i];
        }
    }
    return made;
}

std::vector<Relation> callersOf(const CallTree& tree, const Totals& totals, std::uint32_t function) {
    return relations(tree, totals, {function}, true);
}

std::vector<Relation> calleesOf(const CallTree& tree, const Totals& totals, std::uint32_t function) {
    return relations(tree, totals, {function}, false);
}

std::vector<Relation> callersOf(const CallTree& tree, const Totals& totals, const std::vector<std::uint32_t>& functions) {
    return relations(tree, totals, functions, true);
}

std::vector<Relation> calleesOf(const CallTree& tree, const Totals& totals, const std::vector<std::uint32_t>& functions) {
    return relations(tree, totals, functions, false);
}

std::uint64_t lengthOf(const Profile& profile) {
    return profile.samples.empty() ? 0 : profile.samples.back().timeNs + 1;
}

std::vector<Lane> lanesOf(const Profile& profile, std::size_t parts) {
    std::vector<Lane> lanes;
    if (parts == 0) {
        return lanes;
    }
    const double perPart = static_cast<double>(lengthOf(profile)) / static_cast<double>(parts);
    std::unordered_map<std::uint32_t, std::size_t> ids;
    for (const Profile::Sample& sample : profile.samples) {
        const auto [found, added] = ids.try_emplace(sample.tid, lanes.size());
        if (added) {
            lanes.push_back({sample.tid, 0, std::vector<std::uint32_t>(parts, 0)});
        }
        const double at = static_cast<double>(sample.timeNs) / perPart;
        Lane& lane = lanes[found->second];
        ++lane.samples;
        ++lane.counts[at < static_cast<double>(parts) ? static_cast<std::size_t>(at) : parts - 1];
    }
    std::sort(lanes.begin(), lanes.end(), [](const Lane& a, const Lane& b) { return std::tie(b.samples, a.tid) < std::tie(a.samples, b.tid); });
    return lanes;
}

} // namespace profile
