// One program's CPU profile, with its names and lines: what the views show and what a .ctprofile file holds (docs/profiler-plan.md).
#pragma once

#include <profile/symbols.h>
#include <profile/trace.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace profile {

class Profile {
public:
    static constexpr std::uint32_t kNone = 0xFFFFFFFF;   // for an index: there is none

    // What was recorded, for the person who opens it later. Any of it can be empty.
    struct About {
        std::string program;        // its file name
        std::uint32_t pid = 0;
        std::uint64_t startedAt = 0;   // seconds since 1970, UTC
        std::string preset;         // what it was built with
        std::string commit;         // the source's
        std::string machine;
        std::string note;           // said above every result: "not optimized"
    };
    struct Function {
        std::uint32_t module = 0;   // in `modules`
        std::string name;           // empty: not known; one for each module
        std::vector<std::string> twins;   // as Location::twins
    };
    struct SourceFile {
        std::string path;           // where it was when it was compiled
        Checksum checksum;          // of what was compiled
    };
    // One place in the code.
    struct Frame {
        std::uint32_t function = 0;
        std::uint32_t file = kNone;
        std::uint32_t line = 0;     // 0: not known
        bool inlined = false;       // into the frame that is its caller
    };
    // A frame with its callers. Stacks share the nodes of what they have in common.
    struct Node {
        std::uint32_t caller = kNone;   // always an earlier node
        std::uint32_t frame = 0;
    };
    struct Sample {
        std::uint64_t timeNs = 0;   // since the first one
        std::uint32_t tid = 0;
        std::uint32_t node = 0;     // the innermost
    };

    About about;
    std::uint64_t sampleNs = 0;       // as Trace::sampleNs
    std::uint64_t withoutStack = 0;   // samples left out
    std::uint64_t lostEvents = 0;     // while recording, of the whole PC
    std::vector<std::string> modules;
    std::vector<Function> functions;
    std::vector<SourceFile> files;
    std::vector<Frame> frames;
    std::vector<Node> nodes;
    std::vector<Sample> samples;      // by time
};

// The profile of one process of a recording (0: Trace::busiestProcess()). Nothing of the others is in it.
Profile makeProfile(const Trace& trace, Symbols& symbols, std::uint32_t pid = 0);

// The bytes of a .ctprofile. Reading takes nothing in them for granted: it throws std::runtime_error with a message for the user.
std::string encodeProfile(const Profile& profile);
Profile decodeProfile(const std::string& bytes);

// Saving replaces the file only once all is written. Both throw std::runtime_error.
void saveProfile(const Profile& profile, const std::filesystem::path& file);
Profile loadProfile(const std::filesystem::path& file);

} // namespace profile
