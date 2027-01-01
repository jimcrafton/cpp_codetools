#pragma once

#include "ProfileModel.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Where the pictures of a profile put things, in pixels. No drawing here, so that tests can check it.
namespace codetools
{
    // Without the namespaces, classes and template arguments: "newui::text::PieceTree::at<int>" is "at"; an operator() keeps its class.
    std::string shortName(const std::string& name);

    // A box of the flame graph: a place in the call tree, as wide as its share of the time.
    struct FlameBox
    {
        std::uint32_t node = profile::Profile::kNone;   // in the call tree; kNone: all of them
        std::size_t row = 0;       // 0 is the top: everything
        double left = 0.0;
        double width = 0.0;
        std::size_t samples = 0;
        std::size_t merged = 0;    // not 0: that many calls of `node`, each too narrow to see
    };
    constexpr double kNarrowestBox = 0.5;
    // `zoom` and what called it are as wide as the picture; below it are its calls, hottest first. By row, then from the left. Empty when
    // `zoom` has no samples.
    std::vector<FlameBox> flameBoxes(const ProfileNumbers& numbers, std::uint32_t zoom, double width);

    // An end of a band between the picked function and one that called it, or that it called.
    struct BandNode
    {
        enum class Kind
        {
            Function,
            Rest,       // `others` functions with little time, together
            Itself      // the picked function's own time; for the callers: where nothing called it
        };
        Kind kind = Kind::Function;
        std::uint32_t function = profile::Profile::kNone;
        std::size_t others = 0;
        std::size_t samples = 0;
        double top = 0.0;          // of its box, which is high enough for its text
        double height = 0.0;
        double portTop = 0.0;      // of its part of the picked function's bar, which is in proportion
        double portHeight = 0.0;
    };
    // One side of the picture. `relations`: most samples first. `itself` 0: none.
    std::vector<BandNode> bandsOf(const std::vector<profile::Relation>& relations, std::size_t itself, double height, double boxHeight, double gap);

    // From one mark of a time axis to the next: 1, 2 or 5 of a power of ten, with at most `most` marks.
    std::uint64_t timeStep(std::uint64_t lengthNs, double most);
    // "250 ms", "1.25 s": as exact as `stepNs` asks for.
    std::string timeText(std::uint64_t ns, std::uint64_t stepNs);

    // The files of the code map in their folders. A folder that holds nothing but another folder is one with it: "src/dbg".
    struct MapNode
    {
        std::string name;                      // of a folder, from the one it is in: "src/dbg"
        std::string path;                      // a file's as it was given; a folder's with "/"
        std::size_t parent = 0;                // the first node's is itself
        std::vector<std::size_t> children;     // by name; empty: a file
        std::size_t file = 0;                  // of a file: in the MapFiles
        std::size_t files = 0;                 // in it; of a file: 1
        std::size_t lines = 0;
        std::size_t samples = 0;               // own ones
    };
    // The first is the folder that holds everything; every folder comes before what is in it. `hideSystem`: without the system's files that
    // have no samples. Empty without files.
    std::vector<MapNode> mapTree(const std::vector<MapFile>& files, const FileCosts& costs, bool hideSystem);
    // The folder with that path, however its case is; else the first one.
    std::size_t folderAt(const std::vector<MapNode>& tree, const std::string& path);

    enum class MapSize { Lines, Samples };
    // A box of the code map. Boxes in a folder fill it below its title, their areas in proportion; those of different folders are only
    // about comparable, since titles take room.
    struct MapBox
    {
        enum class Kind
        {
            File,
            Folder,     // what is in it follows
            Closed,     // a folder that has no room for that
            Rest        // `files` files in the folder `node`, each too small to see
        };
        Kind kind = Kind::File;
        std::size_t node = 0;      // in the tree
        std::size_t depth = 0;     // 0: the zoomed folder
        double left = 0.0;
        double top = 0.0;
        double width = 0.0;
        double height = 0.0;
        std::size_t files = 0;
        std::size_t lines = 0;
        std::size_t samples = 0;
    };
    constexpr double kSmallestMapBox = 6.0;   // the side of a square with the least area
    // The folder `zoom` and all that is in it, a folder before its contents. `title`: the height of a folder's name; `edge`: around the
    // contents. By lines, a box's place doesn't depend on the samples. Empty when nothing in `zoom` has a size.
    std::vector<MapBox> mapBoxes(const std::vector<MapNode>& tree, std::size_t zoom, MapSize by, double width, double height, double title, double edge);

    enum class MapSide { Left, Right, Above, Below };
    // The nearest file or closed folder on that side of `from`, for the arrow keys; best one that is level with it.
    std::optional<std::size_t> boxBeside(const std::vector<MapBox>& boxes, std::size_t from, MapSide side);
}
