#include <git/history.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <string>
#include <vector>

namespace {

// "d: b c" is a commit d with the parents b and c.
std::vector<git::Commit> commitsOf(const std::vector<std::string>& lines) {
    std::vector<git::Commit> commits;
    for (const std::string& line : lines) {
        git::Commit commit;
        commit.id = line.substr(0, line.find(':'));
        for (std::size_t at = commit.id.size() + 2; at < line.size();) {
            std::size_t end = line.find(' ', at);
            end = end == std::string::npos ? line.size() : end;
            commit.parents.push_back(line.substr(at, end - at));
            at = end + 1;
        }
        commits.push_back(commit);
    }
    return commits;
}

std::string idsOf(const std::vector<git::Commit>& commits) {
    std::string ids;
    for (const git::Commit& commit : commits) {
        ids += commit.id;
    }
    return ids;
}

// Every line goes on in the next row, and following each parent's line leads to the parent. Empty: all is well.
std::string faultIn(const git::GraphLayout& layout, const git::CommitGraph& graph) {
    std::vector<std::size_t> rowOf(graph.size(), git::CommitGraph::kNone);
    std::size_t shown = 0;
    for (std::size_t r = 0; r < layout.rows.size(); ++r) {
        for (const std::size_t commit : layout.rows[r].commits) {
            rowOf[commit] = r;
            ++shown;
        }
    }
    if (shown != graph.size()) {
        return "commits are missing or twice there";
    }
    for (std::size_t r = 0; r < layout.rows.size(); ++r) {
        const git::GraphRow& row = layout.rows[r];
        const std::string where = " at row " + std::to_string(r);
        if (r + 1 < layout.rows.size()) {
            std::vector<std::size_t> below;
            std::vector<std::size_t> above;
            for (const git::GraphLine& line : row.below) {
                below.push_back(line.to);
            }
            for (const git::GraphLine& line : layout.rows[r + 1].above) {
                above.push_back(line.from);
            }
            for (std::vector<std::size_t>* lanes : {&below, &above}) {
                std::sort(lanes->begin(), lanes->end());
                lanes->erase(std::unique(lanes->begin(), lanes->end()), lanes->end());
            }
            if (below != above) {
                return "lines break off" + where;
            }
        }
        for (const std::size_t parent : graph.parents(row.commits.back())) {
            bool found = false;
            for (const git::GraphLine& start : row.below) {
                std::size_t lane = start.to;
                for (std::size_t next = r + 1; start.from == row.lane && !found && next <= rowOf[parent]; ++next) {
                    const std::vector<git::GraphLine>& above = layout.rows[next].above;
                    const auto line = std::find_if(above.begin(), above.end(), [lane](const git::GraphLine& one) { return one.from == lane; });
                    if (line == above.end()) {
                        break;
                    }
                    lane = line->to;
                    found = next == rowOf[parent] && lane == layout.rows[next].lane;
                }
            }
            if (!found) {
                return "no line to a parent" + where;
            }
        }
    }
    return {};
}

const std::vector<std::string> kMerged = {"g: f e", "f: c", "e: d", "d: c", "c: b", "b: a", "a:"};

}  // namespace

TEST(GitHistory, ReadsCommits) {
    const std::string text = std::string("c1\x01p1 p2\x01") + "1700000000\x01" + "A Name\x01" + "a@example.com\x01" + "Say it" + '\0' + "p1\x01\x01" + "5\x01" + "B\x01" + "b\x01" + '\0';
    const std::vector<git::Commit> commits = git::parseCommits(text);
    ASSERT_EQ(commits.size(), 2u);
    EXPECT_EQ(commits[0].parents, (std::vector<std::string>{"p1", "p2"}));
    EXPECT_EQ(commits[0].time, 1700000000);
    EXPECT_EQ(commits[0].author, "A Name");
    EXPECT_EQ(commits[0].subject, "Say it");
    EXPECT_TRUE(commits[1].parents.empty() && commits[1].subject.empty());
    EXPECT_TRUE(git::parseCommits("").empty());
}

TEST(GitHistory, ACommitComesBeforeItsParentsAndLinesStayTogether) {
    // By date the two lines are mixed.
    EXPECT_EQ(idsOf(git::inGraphOrder(commitsOf({"g: f e", "e: d", "f: c", "d: c", "c: a", "a:"}))), "gedfca");
    EXPECT_EQ(idsOf(git::inGraphOrder(commitsOf({"a:", "b: a", "c: b"}))), "cba") << "clocks that were wrong";
    EXPECT_EQ(idsOf(git::inGraphOrder(commitsOf({"c: b", "b: gone"}))), "cb");
}

TEST(GitHistory, TheMainBranch) {
    using Kind = git::Ref::Kind;
    const git::Ref trunk{"trunk", "1", Kind::Branch, true};
    const git::Ref master{"master", "1", Kind::Branch, false};
    const git::Ref far{"origin/dev", "1", Kind::RemoteBranch, false};
    EXPECT_EQ(git::mainBranchOf({trunk, master, far}, ""), "master");
    EXPECT_EQ(git::mainBranchOf({trunk, master, far}, "origin/trunk"), "trunk");
    EXPECT_EQ(git::mainBranchOf({trunk, far}, "origin/dev"), "origin/dev");
    EXPECT_EQ(git::mainBranchOf({trunk}, ""), "trunk");
    EXPECT_EQ(git::mainBranchOf({{"main", "1", Kind::Tag, false}, trunk}, ""), "trunk") << "a tag is no branch";
    EXPECT_EQ(git::mainBranchOf({}, ""), "");
}

TEST(GitHistory, WhatABranchHasOfItsOwn) {
    const git::CommitGraph graph(commitsOf(kMerged));
    const std::size_t main = graph.indexOf("g");
    const git::CommitGraph::Story merged = graph.storyOf(graph.indexOf("e"), main);
    EXPECT_EQ(merged.into, main);
    EXPECT_EQ(merged.count, 2u);
    EXPECT_TRUE(merged.own[graph.indexOf("d")] && !merged.own[graph.indexOf("c")]);
    EXPECT_FALSE(merged.straight);
    const git::CommitGraph::Story passed = graph.storyOf(graph.indexOf("b"), main);
    EXPECT_TRUE(passed.straight && passed.into == graph.indexOf("b"));
    const git::CommitGraph::Story open = graph.storyOf(graph.indexOf("e"), graph.indexOf("f"));
    EXPECT_EQ(open.into, git::CommitGraph::kNone);
    EXPECT_EQ(open.count, 2u);
    EXPECT_EQ(graph.storyOf(git::CommitGraph::kNone, main).count, 0u);
}

TEST(GitHistory, TheGraphOfAMerge) {
    const std::vector<git::Commit> commits = git::inGraphOrder(commitsOf(kMerged));
    const git::CommitGraph graph(commits);
    ASSERT_EQ(idsOf(commits), "gedfcba");
    const git::GraphLayout all = git::layOut(graph, 0, false, {});
    EXPECT_EQ(faultIn(all, graph), "");
    ASSERT_EQ(all.rows.size(), 7u);
    EXPECT_EQ(all.lanes, 2u);
    EXPECT_TRUE(all.rows[0].merge && all.rows[0].above.empty());
    EXPECT_EQ(all.rows[1].lane, 1u);
    EXPECT_EQ(all.rows[3].lane, 0u) << "the main branch's line stays first";
    EXPECT_EQ(all.rows[4].above, (std::vector<git::GraphLine>{{0, 0, 0}, {1, 0, 1}}));

    const git::GraphLayout folded = git::layOut(graph, 0, true, {});
    EXPECT_EQ(faultIn(folded, graph), "");
    ASSERT_EQ(folded.rows.size(), 6u) << "e and d are one";
    EXPECT_EQ(folded.rows[1].commits, (std::vector<std::size_t>{1, 2}));
    EXPECT_EQ(git::layOut(graph, 0, true, {2}).rows.size(), 7u);
}

TEST(GitHistory, ABranchAheadOfTheMainOneIsBesideIt) {
    const git::CommitGraph graph(commitsOf({"c: b", "b: a", "a:"}));
    const git::GraphLayout layout = git::layOut(graph, 1, false, {});
    EXPECT_EQ(faultIn(layout, graph), "");
    EXPECT_EQ(layout.rows[0].lane, 1u);
    EXPECT_EQ(layout.rows[1].lane, 0u);
    EXPECT_EQ(layout.rows[1].above, (std::vector<git::GraphLine>{{1, 0, 1}}));
    EXPECT_TRUE(git::layOut(git::CommitGraph(), git::CommitGraph::kNone, true, {}).rows.empty());
}

TEST(GitHistory, TheLinesOfAnyHistoryHoldTogether) {
    std::mt19937 random(7);
    for (int round = 0; round < 400; ++round) {
        const std::size_t count = 1 + random() % 60;
        std::vector<std::string> lines;
        for (std::size_t i = count; i-- > 0;) {
            std::string line = std::to_string(i) + ":";
            const std::size_t parents = random() % 10 == 0 ? 0 : random() % 4 == 0 ? 1 + random() % 3 : 1;
            for (std::size_t p = 0; p < parents && i > 0; ++p) {
                line += " " + std::to_string(random() % 3 == 0 ? random() % i : i - 1 - random() % (i < 3 ? i : 3));
            }
            lines.push_back(line);
        }
        const git::CommitGraph graph(git::inGraphOrder(commitsOf(lines)));
        ASSERT_EQ(graph.size(), count);
        for (const bool fold : {false, true}) {
            for (const std::size_t main : {std::size_t(0), count / 2, git::CommitGraph::kNone}) {
                ASSERT_EQ(faultIn(git::layOut(graph, main, fold, {count / 3}), graph), "") << "round " << round << ", main " << main << (fold ? ", folded" : "");
            }
        }
    }
}
