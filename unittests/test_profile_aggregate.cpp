// The numbers behind the Profile tab: known answers, and made-up profiles counted a second time by walking every sample's stack.
#include <profile/aggregate.h>
#include <profile/report.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace profile;

namespace {

constexpr std::uint32_t kNone = Profile::kNone;

// Functions 0.. in one module: those from `ours` on are system code; a frame for each, with its number + 1 as the line.
Profile withFunctions(std::size_t count, std::size_t ours) {
    Profile profile;
    profile.modules = {"a.exe"};
    profile.files = {{"C:\\code\\a.cpp", {}}, {"C:\\Program Files\\Microsoft Visual Studio\\18\\x\\include\\vector", {}}};
    for (std::size_t i = 0; i < count; ++i) {
        profile.functions.push_back({0, "f" + std::to_string(i), {}});
        const std::uint32_t file = i < ours ? 0u : i % 2 == 0 ? 1u : kNone;
        profile.frames.push_back({static_cast<std::uint32_t>(i), file, file == kNone ? 0u : static_cast<std::uint32_t>(i + 1), false});
    }
    return profile;
}

// Outermost first.
void add(Profile& profile, const std::vector<std::uint32_t>& frames, std::uint32_t tid = 1) {
    std::uint32_t caller = kNone;
    for (const std::uint32_t frame : frames) {
        profile.nodes.push_back({caller, frame});
        caller = static_cast<std::uint32_t>(profile.nodes.size() - 1);
    }
    profile.samples.push_back({profile.samples.size() * 100, tid, caller});
}

const FunctionRow* rowOf(const std::vector<FunctionRow>& rows, std::uint32_t function) {
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const FunctionRow& row) { return row.function == function; });
    return found == rows.end() ? nullptr : &*found;
}

using Counts = std::map<std::uint32_t, std::size_t>;

Counts countsOf(const std::vector<Relation>& relations) {
    Counts counts;
    for (const Relation& relation : relations) {
        counts[relation.function] = relation.samples;
    }
    return counts;
}

// The same numbers the slow way.
struct Naive {
    std::size_t samples = 0;
    Counts own;
    Counts total;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t> calls;   // caller, callee

    Naive(const Profile& profile, const CallTree::Options& options, const Selection& selection, const std::vector<bool>& system) {
        for (const Profile::Sample& sample : profile.samples) {
            const std::vector<std::uint32_t>& threads = selection.threads;
            if (sample.timeNs < selection.fromNs || sample.timeNs >= selection.toNs ||
                (!threads.empty() && std::find(threads.begin(), threads.end(), sample.tid) == threads.end())) {
                continue;
            }
            ++samples;
            std::vector<std::uint32_t> stack;   // innermost first
            for (std::uint32_t at = sample.node; at != kNone; at = profile.nodes[at].caller) {
                const Profile::Frame& frame = profile.frames[profile.nodes[at].frame];
                if ((!frame.inlined || options.inlined) && !(options.hideSystem && system[frame.function])) {
                    stack.push_back(frame.function);
                }
            }
            if (stack.empty()) {
                stack.push_back(kNone);
            }
            ++own[stack.front()];
            for (const std::uint32_t function : std::set<std::uint32_t>(stack.begin(), stack.end())) {
                ++total[function];
            }
            std::set<std::pair<std::uint32_t, std::uint32_t>> pairs;
            for (std::size_t i = 1; i < stack.size(); ++i) {
                pairs.insert({stack[i], stack[i - 1]});
            }
            for (const auto& pair : pairs) {
                ++calls[pair];
            }
        }
    }
};

} // namespace

TEST(ProfileAggregate, SystemCodeIsKnownByItsSource) {
    EXPECT_TRUE(isSystemSource("C:\\Program Files\\Microsoft Visual Studio\\18\\Community\\VC\\Tools\\MSVC\\14.50\\include\\vector"));
    EXPECT_TRUE(isSystemSource("c:/program files (x86)/windows kits/10/include/10.0.28000.0/ucrt/string.h"));
    EXPECT_TRUE(isSystemSource("F:\\1\\s\\src\\vctools\\crt\\vcstartup\\src\\startup\\exe_common.inl"));
    EXPECT_TRUE(isSystemSource("minkernel\\crts\\ucrt\\src\\appcrt\\heap\\malloc.cpp"));
    EXPECT_FALSE(isSystemSource("C:\\code\\cpp_codetools\\ide\\main.cpp"));
}

TEST(ProfileAggregate, HiddenSystemTimeGoesToTheFunctionThatCalledIt) {
    // Ours: 0 main, 1 work, 2 callback. The system's: 3 start, 4 vector, 5 kernel.
    Profile profile = withFunctions(6, 3);
    add(profile, {3, 0, 1, 4, 5});     // work's vector, in the kernel
    add(profile, {3, 0, 4, 2});        // main sorts, which calls back
    add(profile, {3, 0, 1});
    add(profile, {3, 5}, 2);           // none of ours
    CallTree::Options options;
    const std::vector<FunctionRow> all = makeReport(profile, options);
    EXPECT_EQ(rowOf(all, 5)->own, 2u);
    EXPECT_EQ(rowOf(all, 3)->total, 4u);

    options.hideSystem = true;
    const CallTree tree(profile, options);
    EXPECT_TRUE(tree.hidesSystem());
    const Totals totals = *aggregate(profile, tree, {});
    EXPECT_EQ(totals.samples, 4u);
    ASSERT_EQ(totals.functions.size(), 4u);
    EXPECT_EQ(rowOf(totals.functions, 1)->own, 2u);
    EXPECT_EQ(rowOf(totals.functions, 1)->line, 2u) << "work's own line, not the vector's";
    EXPECT_EQ(rowOf(totals.functions, 2)->own, 1u);
    EXPECT_EQ(rowOf(totals.functions, 0)->total, 3u);
    EXPECT_EQ(rowOf(totals.functions, kNone)->own, 1u) << "said, not lost";
    EXPECT_EQ(countsOf(calleesOf(tree, totals, 0)), (Counts{{1, 2}, {2, 1}})) << "as if called directly";
    EXPECT_EQ(countsOf(callersOf(tree, totals, 0)), Counts{}) << "start is hidden";

    // One thread, and a part of the time.
    Selection selection;
    selection.threads = {2};
    EXPECT_EQ(aggregate(profile, tree, selection)->samples, 1u);
    selection = {};
    selection.fromNs = 100;
    selection.toNs = 300;
    const Totals part = *aggregate(profile, tree, selection);
    EXPECT_EQ(part.samples, 2u);
    EXPECT_EQ(rowOf(part.functions, 1)->own, 1u);
    selection.toNs = 50;
    EXPECT_EQ(aggregate(profile, tree, selection)->samples, 0u) << "ends before it starts";
}

TEST(ProfileAggregate, WithoutOwnCodeNothingIsHidden) {
    Profile profile = withFunctions(3, 0);
    add(profile, {0, 1, 2});
    CallTree::Options options;
    options.hideSystem = true;
    const CallTree tree(profile, options);
    EXPECT_FALSE(tree.hidesSystem());
    EXPECT_EQ(aggregate(profile, tree, {})->functions.size(), 3u);
    const Profile empty;
    EXPECT_TRUE(makeReport(empty, options).empty());
    EXPECT_TRUE(lanesOf(empty, 10).empty());
}

TEST(ProfileAggregate, RecursionCountsOnce) {
    Profile profile = withFunctions(3, 3);
    add(profile, {0, 1, 2, 1, 2, 1});
    add(profile, {0, 1, 1, 1});
    const CallTree tree(profile, {});
    const Totals totals = *aggregate(profile, tree, {});
    EXPECT_EQ(rowOf(totals.functions, 1)->total, 2u);
    EXPECT_EQ(rowOf(totals.functions, 2)->total, 1u);
    EXPECT_EQ(countsOf(calleesOf(tree, totals, 1)), (Counts{{1, 1}, {2, 1}}));
    EXPECT_EQ(countsOf(callersOf(tree, totals, 1)), (Counts{{0, 2}, {1, 1}, {2, 1}}));
}

TEST(ProfileAggregate, AgreesWithWalkingEveryStack) {
    std::mt19937 random(7);
    const auto below = [&](std::size_t limit) { return static_cast<std::uint32_t>(random() % limit); };
    for (int round = 0; round < 60; ++round) {
        const std::size_t functions = 2 + below(9);
        const std::size_t ours = 1 + below(functions);
        Profile profile = withFunctions(functions, ours);
        for (std::size_t i = 0; i < functions; ++i) {   // the same functions, inlined
            Profile::Frame frame = profile.frames[i];
            frame.inlined = true;
            profile.frames.push_back(frame);
        }
        for (std::uint32_t i = 0; i < 200; ++i) {
            const std::uint32_t caller = i < 3 || below(12) == 0 ? kNone : below(i);
            profile.nodes.push_back({caller, caller == kNone ? below(functions) : below(2 * functions)});
        }
        for (std::size_t i = 0; i < 300; ++i) {
            profile.samples.push_back({i * 10, below(4), below(200)});
        }
        std::vector<bool> system(functions);
        for (std::size_t i = 0; i < functions; ++i) {
            system[i] = i >= ours;
        }
        Selection selection;
        if (round % 3 == 1) {
            selection.fromNs = below(1000);
            selection.toNs = 1000 + below(3000);
        } else if (round % 3 == 2) {
            selection.threads = {3, 1};
        }
        for (const bool hide : {false, true}) {
            for (const bool inlined : {false, true}) {
                CallTree::Options options;
                options.hideSystem = hide;
                options.inlined = inlined;
                const CallTree tree(profile, options);
                const Totals totals = *aggregate(profile, tree, selection);
                const Naive naive(profile, options, selection, system);
                EXPECT_EQ(totals.samples, naive.samples);
                Counts own;
                Counts total;
                for (const FunctionRow& row : totals.functions) {
                    total[row.function] = row.total;
                    if (row.own != 0) {
                        own[row.function] = row.own;
                    }
                }
                EXPECT_EQ(own, naive.own);
                EXPECT_EQ(total, naive.total);
                // Grouped by function they are the same; and by two functions together, counted the slow way.
                std::vector<std::uint32_t> byFunction;
                std::vector<std::uint32_t> byPair;
                for (const Profile::Frame& frame : profile.frames) {
                    byFunction.push_back(frame.function);
                    byPair.push_back(frame.function / 2 == 1 ? kNone : frame.function / 2);
                }
                const std::vector<GroupSamples> grouped = *samplesOf(profile, tree, selection, byFunction, functions);
                for (std::uint32_t function = 0; function < functions; ++function) {
                    EXPECT_EQ(grouped[function].own, own.count(function) != 0 ? own[function] : 0u);
                    EXPECT_EQ(grouped[function].total, total.count(function) != 0 ? total[function] : 0u);
                }
                Profile paired = profile;   // the same with each two functions made one
                std::vector<bool> none(functions, false);
                if (!hide) {
                    for (Profile::Frame& frame : paired.frames) {
                        frame.function /= 2;
                    }
                    Naive slow(paired, options, selection, none);
                    const std::vector<GroupSamples> pairs = *samplesOf(profile, tree, selection, byPair, functions);
                    for (std::uint32_t pair = 0; pair < (functions + 1) / 2; ++pair) {
                        EXPECT_EQ(pairs[pair].own, pair == 1 ? 0u : slow.own[pair]);
                        EXPECT_EQ(pairs[pair].total, pair == 1 ? 0u : slow.total[pair]);
                    }
                }
                if (!hide) {   // the callers of the first two looked at as one, as if they were one
                    Profile joined = profile;
                    for (Profile::Frame& frame : joined.frames) {
                        frame.function = frame.function == 1 ? 0 : frame.function;
                    }
                    const CallTree joinedTree(joined, options);
                    const Totals joinedTotals = *aggregate(joined, joinedTree, selection);
                    const auto others = [](Counts counts) {
                        counts.erase(0);
                        counts.erase(1);
                        return counts;
                    };
                    EXPECT_EQ(others(countsOf(callersOf(tree, totals, {0, 1}))), others(countsOf(callersOf(joinedTree, joinedTotals, 0))));
                    EXPECT_EQ(others(countsOf(calleesOf(tree, totals, {0, 1}))), others(countsOf(calleesOf(joinedTree, joinedTotals, 0))));
                }
                for (std::uint32_t function = 0; function < functions; ++function) {
                    Counts callers;
                    Counts callees;
                    for (const auto& [pair, count] : naive.calls) {
                        if (pair.second == function) {
                            callers[pair.first] = count;
                        }
                        if (pair.first == function) {
                            callees[pair.second] = count;
                        }
                    }
                    EXPECT_EQ(countsOf(callersOf(tree, totals, function)), callers);
                    EXPECT_EQ(countsOf(calleesOf(tree, totals, function)), callees);
                }
            }
        }
        if (HasFailure()) {
            FAIL() << "round " << round;
        }
    }
}

TEST(ProfileAggregate, LanesHoldEverySampleBusiestFirst) {
    Profile profile = withFunctions(1, 1);
    for (const std::uint32_t tid : {7u, 8u, 8u, 8u, 7u, 8u}) {
        add(profile, {0}, tid);
    }
    EXPECT_EQ(lengthOf(profile), 501u);
    const std::vector<Lane> lanes = lanesOf(profile, 2);
    ASSERT_EQ(lanes.size(), 2u);
    EXPECT_EQ(lanes[0].tid, 8u);
    EXPECT_EQ(lanes[0].samples, 4u);
    EXPECT_EQ(lanes[0].counts, (std::vector<std::uint32_t>{2, 2}));
    EXPECT_EQ(lanes[1].counts, (std::vector<std::uint32_t>{1, 1}));
}

TEST(ProfileAggregate, ANewerSelectionStopsIt) {
    Profile profile = withFunctions(2, 2);
    add(profile, {0, 1});
    std::atomic<bool> cancelled{true};
    EXPECT_FALSE(aggregate(profile, CallTree(profile, {}), {}, &cancelled));
    EXPECT_FALSE(samplesOf(profile, CallTree(profile, {}), {}, {0, 0}, 1, &cancelled));
    EXPECT_TRUE(CallTree(profile, {}, &cancelled).nodes().empty());
    cancelled = false;
    EXPECT_TRUE(aggregate(profile, CallTree(profile, {}, &cancelled), {}, &cancelled));
}

// A minute of eight busy threads (docs/profiler-plan.md, Model). The time counts in a Release build only.
TEST(ProfileAggregate, TwoMillionSamplesAreQuick) {
    std::mt19937 random(11);
    Profile profile = withFunctions(5000, 3500);
    for (std::uint32_t i = 0; i < 200000; ++i) {
        // Chains of about 30, as real stacks are.
        const std::uint32_t caller = i < 8 ? kNone : random() % 30 == 0 ? static_cast<std::uint32_t>(random() % i) : i - 1 - static_cast<std::uint32_t>(random() % 4);
        profile.nodes.push_back({caller, static_cast<std::uint32_t>(random() % 5000)});
    }
    profile.samples.reserve(2000000);
    for (std::size_t i = 0; i < 2000000; ++i) {
        profile.samples.push_back({i * 31000, static_cast<std::uint32_t>(random() % 8), static_cast<std::uint32_t>(random() % 200000)});
    }
    const auto timed = [](const char* what, const auto& work) {
        const auto from = std::chrono::steady_clock::now();
        work();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
        std::printf("%s: %.1f ms\n", what, ms);
        return ms;
    };
    CallTree::Options options;
    options.hideSystem = true;
    std::optional<CallTree> tree;
    Totals totals;
    Selection selection;
    const double made = timed("call tree", [&]() { tree.emplace(profile, options); });
    const double whole = timed("everything", [&]() { totals = *aggregate(profile, *tree, selection); });
    selection.fromNs = 10000000000;
    selection.threads = {1, 2, 5};
    const double part = timed("a time and three threads", [&]() { totals = *aggregate(profile, *tree, selection); });
    const double details = timed("callers and callees", [&]() {
        callersOf(*tree, totals, totals.functions.front().function);
        calleesOf(*tree, totals, totals.functions.front().function);
    });
    timed("lanes", [&]() { lanesOf(profile, 1000); });
#ifdef NDEBUG
    EXPECT_LT(made + whole + details, 200.0);
    EXPECT_LT(part + details, 200.0);
#else
    (void)made, (void)whole, (void)part, (void)details;
#endif
}
