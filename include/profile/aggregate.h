// Where a profile's time went, for a part of it: per function, per place in the call tree, and per thread over time. Everything that
// shows numbers of a profile takes them from here (docs/profiler-plan.md, PF-2).
#pragma once

#include <profile/profile.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace profile {

// What is looked at. The same for every view.
struct Selection {
    std::uint64_t fromNs = 0;
    std::uint64_t toNs = std::numeric_limits<std::uint64_t>::max();   // not included
    std::vector<std::uint32_t> threads;   // empty: all
};

// A source file that comes with Visual Studio or Windows, or was compiled by Microsoft into its libraries.
bool isSystemSource(const std::string& path);

// The stacks of a profile with the callers of one function put together, whatever line they called from. Made once for each way to look at
// it; the selection only changes the numbers.
class CallTree {
public:
    struct Options {
        // Time in functions without a source file, or with one of isSystemSource(), is that of the function that called them. Without effect
        // when no function would be left.
        bool hideSystem = false;
        // Inlined functions are on their own; else their time is that of the function they were compiled into.
        bool inlined = false;
    };
    struct Node {
        std::uint32_t caller = Profile::kNone;     // always an earlier node
        std::uint32_t function = Profile::kNone;   // in Profile::functions; kNone: all of the stack is system code that is hidden
        bool again = false;                        // the function is one of the callers too
    };
    // Where a node of the profile is.
    struct Place {
        std::uint32_t node = Profile::kNone;       // in nodes(); kNone: nowhere
        std::uint32_t frame = Profile::kNone;      // the one that counts, in Profile::frames
    };

    // Empty when `cancelled` became true.
    CallTree(const Profile& profile, const Options& options, const std::atomic<bool>* cancelled = nullptr);

    const std::vector<Node>& nodes() const { return nodes_; }
    const std::vector<Place>& places() const { return places_; }   // by the profile's nodes
    bool hidesSystem() const { return hidesSystem_; }

private:
    std::vector<Node> nodes_;
    std::vector<Place> places_;
    bool hidesSystem_ = false;
};

struct FunctionRow {
    std::uint32_t function = 0;   // in Profile::functions; kNone as in CallTree::Node
    std::uint32_t file = Profile::kNone;   // of its hottest line, in Profile::files
    std::uint32_t line = 0;       // the line with most of `own`, or 0
    std::size_t own = 0;          // samples in it
    std::size_t total = 0;        // samples in it or in something it called; once per sample, recursion or not
};

struct Totals {
    std::size_t samples = 0;             // in the selection
    std::vector<std::size_t> own;        // by the call tree's nodes
    std::vector<std::size_t> total;      // with everything below
    std::vector<FunctionRow> functions;  // those that have samples, by own, then total
};

// nullopt: `cancelled` became true, because a newer selection wants an answer.
std::optional<Totals> aggregate(const Profile& profile, const CallTree& tree, const Selection& selection, const std::atomic<bool>* cancelled = nullptr);

// The samples of places in the code that are looked at together: a line, a loop, all instances of a template.
struct GroupSamples {
    std::size_t own = 0;     // in it
    std::size_t total = 0;   // in it or in something it called; once per sample, recursion or not
};
// By group. `groupOf`: the group of each of Profile::frames, below `groups`, or kNone. Which frames count is the tree's: with
// Options::inlined, code that was inlined counts where it was written, and for the call too in `total`. nullopt: as aggregate().
std::optional<std::vector<GroupSamples>> samplesOf(const Profile& profile, const CallTree& tree, const Selection& selection, const std::vector<std::uint32_t>& groupOf,
                                                   std::size_t groups, const std::atomic<bool>* cancelled = nullptr);

// A function's callers, or what it called, by samples: those in which one called the other directly, each counted once.
struct Relation {
    std::uint32_t function = 0;
    std::size_t samples = 0;
};
std::vector<Relation> callersOf(const CallTree& tree, const Totals& totals, std::uint32_t function);
std::vector<Relation> calleesOf(const CallTree& tree, const Totals& totals, std::uint32_t function);
// The same for functions looked at as one, such as the instances of a template.
std::vector<Relation> callersOf(const CallTree& tree, const Totals& totals, const std::vector<std::uint32_t>& functions);
std::vector<Relation> calleesOf(const CallTree& tree, const Totals& totals, const std::vector<std::uint32_t>& functions);

// One thread's samples over the whole profile's time.
struct Lane {
    std::uint32_t tid = 0;
    std::size_t samples = 0;
    std::vector<std::uint32_t> counts;   // in each of the equally long parts of lengthOf()
};
std::uint64_t lengthOf(const Profile& profile);   // ns, to just after the last sample
// Busiest first.
std::vector<Lane> lanesOf(const Profile& profile, std::size_t parts);

} // namespace profile
