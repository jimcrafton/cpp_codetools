// Where the pictures of a profile put things (ide/profile/ProfileLayout).

#include "../ide/profile/ProfileLayout.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using codetools::BandNode;
using codetools::FlameBox;
using codetools::ProfileNumbers;
using profile::Profile;

namespace {

// main (100 samples) calls a (60), b (38), c and d (1 each); a calls e (30).
ProfileNumbers numbers() {
    Profile shown;
    shown.modules = {"tiny.exe"};
    for (std::uint32_t i = 0; i < 6; ++i) {
        shown.functions.push_back({0, std::string(1, static_cast<char>('a' + i)), {}});
        shown.frames.push_back({i, Profile::kNone, 0, false});
    }
    shown.nodes = {{Profile::kNone, 5}, {0, 0}, {0, 1}, {0, 2}, {0, 3}, {1, 4}};
    std::uint64_t time = 0;
    for (const auto& [node, count] : {std::pair<std::uint32_t, int>{1, 30}, {5, 30}, {2, 38}, {3, 1}, {4, 1}}) {
        for (int i = 0; i < count; ++i) {
            shown.samples.push_back({time++, 1, node});
        }
    }
    ProfileNumbers made;
    made.tree = std::make_shared<const profile::CallTree>(shown, profile::CallTree::Options());
    made.totals = *profile::aggregate(shown, *made.tree, {});
    made.calls = {{1, 2, 3, 4}, {5}, {}, {}, {}, {}, {0}};
    return made;
}

std::string textOf(const std::vector<FlameBox>& boxes) {
    std::string text;
    for (const FlameBox& box : boxes) {
        text += std::to_string(box.row) + ":" + (box.node == Profile::kNone ? "all" : std::to_string(box.node)) + (box.merged != 0 ? "+" + std::to_string(box.merged) : "") +
                "@" + std::to_string(static_cast<int>(box.left + 0.5)) + "-" + std::to_string(static_cast<int>(box.left + box.width + 0.5)) + " ";
    }
    return text;
}

} // namespace

TEST(ProfileLayout, ANameWithoutWhatIsAroundIt) {
    for (const auto& [name, expected] : std::vector<std::pair<std::string, std::string>>{
             {"main", "main"},
             {"newui::text::PieceTree::at", "at"},
             {"std::vector<std::pair<int,a::b>,x::y>::push_back<int>", "push_back"},
             {"newui::text::`anonymous namespace'::pieces", "pieces"},
             {"<lambda_a2dd62483d38916f90867d3d3b217603>::operator()", "lambda::operator()"},
             {"a::B<c::D>::operator<", "B::operator<"},
             {"a::B::operator->", "B::operator->"},
             {"a::f(b::C)", "f"},
             {"(no name)", "(no name)"},
             {"(no caller of yours)", "(no caller of yours)"},
             {"odd::", "odd::"},
             {"", ""}}) {
        EXPECT_EQ(codetools::shortName(name), expected) << name;
    }
}

TEST(ProfileLayout, AFlameGraphIsAsWideAsTheTime) {
    const ProfileNumbers all = numbers();
    EXPECT_EQ(textOf(flameBoxes(all, Profile::kNone, 1000.0)), "0:all@0-1000 1:0@0-1000 2:1@0-600 2:2@600-980 2:3@980-990 2:4@990-1000 3:5@0-300 ");
    EXPECT_EQ(textOf(flameBoxes(all, 1, 1000.0)), "0:all@0-1000 1:0@0-1000 2:1@0-1000 3:5@0-500 ") << "its callers stay above it";
    const std::vector<FlameBox> narrow = flameBoxes(all, Profile::kNone, 40.0);   // 0.4 pixels a sample
    ASSERT_EQ(narrow.size(), 6u);
    EXPECT_EQ(narrow[4].merged, 2u) << "c and d are too narrow alone";
    EXPECT_EQ(narrow[4].samples, 2u);
    EXPECT_EQ(narrow[4].node, 0u) << "their caller";
    EXPECT_TRUE(flameBoxes(all, Profile::kNone, 0.0).empty());
    EXPECT_TRUE(flameBoxes(all, 99, 100.0).empty());
}

TEST(ProfileLayout, BandsFillTheirSideAndFoldWhatHasNoRoom) {
    const std::vector<profile::Relation> relations = {{1, 50}, {2, 30}, {3, 5}, {4, 5}};
    const std::vector<BandNode> all = codetools::bandsOf(relations, 10, 500.0, 30.0, 5.0);
    ASSERT_EQ(all.size(), 5u);
    EXPECT_EQ(all.back().kind, BandNode::Kind::Itself);
    EXPECT_DOUBLE_EQ(all.back().top + all.back().height, 500.0);
    EXPECT_DOUBLE_EQ(all.back().portTop + all.back().portHeight, 500.0);
    EXPECT_DOUBLE_EQ(all[0].portHeight, 250.0) << "in proportion";
    EXPECT_GE(all[2].height, 30.0);

    const std::vector<BandNode> few = codetools::bandsOf(relations, 10, 100.0, 30.0, 5.0);
    ASSERT_EQ(few.size(), 3u);
    EXPECT_EQ(few[0].function, 1u);
    EXPECT_EQ(few[1].kind, BandNode::Kind::Rest);
    EXPECT_EQ(few[1].others, 3u);
    EXPECT_EQ(few[1].samples, 40u);
    EXPECT_EQ(few[2].kind, BandNode::Kind::Itself);
    EXPECT_DOUBLE_EQ(few[2].top + few[2].height, 100.0);

    EXPECT_TRUE(codetools::bandsOf(relations, 10, 20.0, 30.0, 5.0).empty()) << "no room";
    EXPECT_TRUE(codetools::bandsOf(relations, 10, -5.0, 30.0, 5.0).empty());
    EXPECT_TRUE(codetools::bandsOf({}, 0, 100.0, 30.0, 5.0).empty());
}

TEST(ProfileLayout, TimesAreAsExactAsTheirSteps) {
    constexpr std::uint64_t kMs = 1000000;
    EXPECT_EQ(codetools::timeStep(4200 * kMs, 8.0), 1000 * kMs);
    EXPECT_EQ(codetools::timeStep(100 * kMs, 10.0), 10 * kMs);
    EXPECT_EQ(codetools::timeStep(100 * kMs, 0.0), 100 * kMs);
    EXPECT_GT(codetools::timeStep(UINT64_MAX, 1.0), 0u) << "ends";
    EXPECT_EQ(codetools::timeText(0, kMs), "0");
    EXPECT_EQ(codetools::timeText(250 * kMs, 50 * kMs), "250 ms");
    EXPECT_EQ(codetools::timeText(1250 * kMs, 50 * kMs), "1.25 s");
    EXPECT_EQ(codetools::timeText(2000 * kMs, 1000 * kMs), "2 s");
    EXPECT_EQ(codetools::timeText(1500000, 500000), "1.5 ms");
}
