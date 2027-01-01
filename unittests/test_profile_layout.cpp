// Where the pictures of a profile put things (ide/profile/ProfileLayout).

#include "../ide/profile/ProfileLayout.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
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

namespace {

using codetools::FileCosts;
using codetools::MapBox;
using codetools::MapFile;
using codetools::MapNode;
using codetools::MapSize;

struct Project {
    std::vector<MapFile> files;
    FileCosts costs;
    void add(const std::string& path, std::size_t lines, std::size_t samples = 0, bool system = false) {
        files.push_back({path, lines, static_cast<std::uint32_t>(costs.files.size()), system});
        costs.files.push_back({samples, samples});
    }
    std::vector<MapNode> tree(bool hideSystem = true) const { return mapTree(files, costs, hideSystem); }
};

std::string textOf(const std::vector<MapNode>& tree) {
    std::string text;
    for (std::size_t i = 0; i < tree.size(); ++i) {
        const MapNode& node = tree[i];
        text += std::to_string(node.parent) + " " + node.name + (node.children.empty() ? "" : "/ " + std::to_string(node.files) + " files") + " " + std::to_string(node.lines) + " " +
                std::to_string(node.samples) + "\n";
    }
    return text;
}

// What must hold for any picture: everything is inside its folder and nothing else is on it, areas are in proportion, and the numbers
// of what is drawn without contents add up.
void check(const std::vector<MapNode>& tree, const std::vector<MapBox>& boxes, MapSize by) {
    ASSERT_FALSE(boxes.empty());
    std::size_t lines = 0;
    std::size_t samples = 0;
    std::size_t files = 0;
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        const MapBox& box = boxes[i];
        EXPECT_GT(box.width, 0.0) << i;
        EXPECT_GT(box.height, 0.0) << i;
        if (box.kind != MapBox::Kind::Folder) {
            lines += box.lines;
            samples += box.samples;
            files += box.files;
            continue;
        }
        double perArea = 0.0;
        for (std::size_t c = i + 1; c < boxes.size() && boxes[c].depth > box.depth; ++c) {
            const MapBox& in = boxes[c];
            EXPECT_GE(in.left, box.left - 1e-6);
            EXPECT_GE(in.top, box.top - 1e-6);
            EXPECT_LE(in.left + in.width, box.left + box.width + 1e-6);
            EXPECT_LE(in.top + in.height, box.top + box.height + 1e-6);
            if (in.depth != box.depth + 1) {
                continue;
            }
            const double now = static_cast<double>(by == MapSize::Lines ? in.lines : in.samples) / (in.width * in.height);
            perArea = perArea == 0.0 ? now : perArea;
            EXPECT_NEAR(now / perArea, 1.0, 1e-6) << tree[in.node].path;
            for (std::size_t o = c + 1; o < boxes.size() && boxes[o].depth > box.depth; ++o) {
                const MapBox& other = boxes[o];
                if (other.depth == in.depth) {
                    const bool apart = other.left >= in.left + in.width - 1e-6 || in.left >= other.left + other.width - 1e-6 || other.top >= in.top + in.height - 1e-6 ||
                                       in.top >= other.top + other.height - 1e-6;
                    EXPECT_TRUE(apart) << tree[in.node].path << " and " << tree[other.node].path;
                }
            }
        }
    }
    const MapNode& all = tree[boxes[0].node];
    EXPECT_EQ(samples, all.samples);
    if (by == MapSize::Lines) {
        EXPECT_EQ(lines, all.lines);
        EXPECT_EQ(files, all.files);
    }
}

} // namespace

TEST(ProfileLayout, TheFoldersOfTheCodeMap) {
    Project project;
    project.add("C:\\code\\app\\src\\dbg\\a.cpp", 100, 5);
    project.add("c:/code/app/src/dbg/b.cpp", 50);
    project.add("C:\\Code\\App\\ide\\view.cpp", 200, 20);
    project.add("C:\\code\\app\\ide\\profile\\map.cpp", 0, 1);
    project.add("C:\\Program Files\\Kit\\vector", 3000, 0, true);
    EXPECT_EQ(textOf(project.tree()),
              "0 C:/code/app/ 4 files 351 26\n"
              "0 ide/ 2 files 201 21\n"
              "0 src/dbg/ 2 files 150 5\n"
              "1 profile/ 1 files 1 1\n"
              "1 view.cpp 200 20\n"
              "2 a.cpp 100 5\n"
              "2 b.cpp 50 0\n"
              "3 map.cpp 1 1\n");
    EXPECT_EQ(textOf(project.tree(false)).find("0 C:/ 5 files 3351 26\n0 code/app/ 4 files 351 26\n0 Program Files/Kit/ 1 files 3000 0\n"), 0u);
    const std::vector<MapNode> tree = project.tree();
    EXPECT_EQ(tree[codetools::folderAt(tree, "c:\\code\\app\\SRC\\dbg")].name, "src/dbg");
    EXPECT_EQ(codetools::folderAt(tree, "C:/code/app/gone"), 0u);

    // A system file with samples of its own is there whatever is hidden: the numbers have to add up.
    project.costs.files[4].own = 2;
    EXPECT_EQ(project.tree()[0].samples, 28u);
    EXPECT_TRUE(codetools::mapTree({}, {}, true).empty());
}

TEST(ProfileLayout, TheBoxesOfTheCodeMap) {
    // One folder of 100 x 100 inside, without title and edge: 6000, 3000 and 1000 of 10000.
    Project flat;
    flat.add("C:\\p\\a.cpp", 6000, 1);
    flat.add("C:\\p\\b.cpp", 3000, 99);
    flat.add("C:\\p\\c.cpp", 1000);
    std::vector<MapNode> tree = flat.tree();
    std::vector<MapBox> boxes = mapBoxes(tree, 0, MapSize::Lines, 100.0, 100.0, 0.0, 0.0);
    const auto areas = [&]() {
        std::string text;
        for (const MapBox& box : boxes) {
            char line[80];
            std::snprintf(line, sizeof(line), "%s %.0f,%.0f %.0fx%.0f\n", box.kind == MapBox::Kind::Rest ? "rest" : tree[box.node].name.c_str(), box.left, box.top, box.width, box.height);
            text += line;
        }
        return text;
    };
    EXPECT_EQ(areas(), "C:/p 0,0 100x100\na.cpp 0,0 60x100\nb.cpp 60,0 40x75\nc.cpp 60,75 40x25\n");
    check(tree, boxes, MapSize::Lines);
    boxes = mapBoxes(tree, 0, MapSize::Samples, 100.0, 100.0, 0.0, 0.0);
    EXPECT_EQ(boxes.size(), 3u) << "a file without samples has no size";
    check(tree, boxes, MapSize::Samples);

    // Other samples: the same boxes by lines.
    const std::vector<MapBox> before = mapBoxes(tree, 0, MapSize::Lines, 317.0, 211.0, 18.0, 2.0);
    flat.costs.files[2].own = 1000;
    const std::vector<MapBox> after = mapBoxes(flat.tree(), 0, MapSize::Lines, 317.0, 211.0, 18.0, 2.0);
    ASSERT_EQ(before.size(), after.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_EQ(std::tie(before[i].left, before[i].top, before[i].width, before[i].height), std::tie(after[i].left, after[i].top, after[i].width, after[i].height));
    }

    // Nothing to show.
    EXPECT_TRUE(mapBoxes({}, 0, MapSize::Lines, 100.0, 100.0, 18.0, 2.0).empty());
    EXPECT_TRUE(mapBoxes(tree, 0, MapSize::Lines, 0.0, 100.0, 18.0, 2.0).empty());
    flat.costs = {};
    EXPECT_TRUE(mapBoxes(flat.tree(), 0, MapSize::Samples, 100.0, 100.0, 18.0, 2.0).empty()) << "a selection without samples";
}

TEST(ProfileLayout, ACodeMapOfManyFilesAtEverySize) {
    Project project;
    std::uint32_t random = 1;
    const auto next = [&random](std::uint32_t below) {
        random = random * 1664525u + 1013904223u;
        return (random >> 8) % below;
    };
    for (std::size_t i = 0; i < 1200; ++i) {
        std::string path = "C:/project";
        for (std::uint32_t depth = next(4); depth > 0; --depth) {
            path += "/folder" + std::to_string(next(5));
        }
        const std::size_t lines = next(20) == 0 ? next(12000) : next(500);
        project.add(path + "/file" + std::to_string(i) + ".cpp", lines, next(8) == 0 ? next(300) : 0);
    }
    const std::vector<MapNode> tree = project.tree();
    bool rest = false;
    bool closed = false;
    for (const MapSize by : {MapSize::Lines, MapSize::Samples}) {
        for (const auto& [width, height] : {std::pair<double, double>{1500.0, 900.0}, {400.0, 700.0}, {90.0, 60.0}, {10.0, 10.0}}) {
            const std::vector<MapBox> boxes = mapBoxes(tree, 0, by, width, height, 18.0, 2.0);
            check(tree, boxes, by);
            for (const MapBox& box : boxes) {
                rest = rest || (box.kind == MapBox::Kind::Rest && box.files > 1);
                closed = closed || box.kind == MapBox::Kind::Closed;
            }
        }
    }
    EXPECT_TRUE(rest);
    EXPECT_TRUE(closed);
    // Zoomed in on each folder.
    for (std::size_t i = 0; i < tree.size(); ++i) {
        if (!tree[i].children.empty()) {
            check(tree, mapBoxes(tree, i, MapSize::Lines, 800.0, 600.0, 18.0, 2.0), MapSize::Lines);
        }
    }
}

TEST(ProfileLayout, TheArrowKeysOnTheCodeMap) {
    // a is left of b, which is above c; the rest is no place to go to.
    std::vector<MapBox> boxes(5);
    const auto put = [&](std::size_t i, MapBox::Kind kind, double left, double top, double width, double height) {
        boxes[i].kind = kind;
        boxes[i].left = left;
        boxes[i].top = top;
        boxes[i].width = width;
        boxes[i].height = height;
    };
    put(0, MapBox::Kind::Folder, 0, 0, 100, 100);
    put(1, MapBox::Kind::File, 0, 0, 60, 100);
    put(2, MapBox::Kind::File, 60, 0, 40, 70);
    put(3, MapBox::Kind::Closed, 60, 70, 20, 30);
    put(4, MapBox::Kind::Rest, 80, 70, 20, 30);
    using codetools::boxBeside;
    using codetools::MapSide;
    EXPECT_EQ(boxBeside(boxes, 1, MapSide::Right), 2u) << "level with the middle";
    EXPECT_EQ(boxBeside(boxes, 2, MapSide::Below), 3u);
    EXPECT_EQ(boxBeside(boxes, 3, MapSide::Above), 2u);
    EXPECT_EQ(boxBeside(boxes, 3, MapSide::Left), 1u);
    EXPECT_EQ(boxBeside(boxes, 3, MapSide::Right), std::nullopt);
    EXPECT_EQ(boxBeside(boxes, 1, MapSide::Left), std::nullopt);
}
