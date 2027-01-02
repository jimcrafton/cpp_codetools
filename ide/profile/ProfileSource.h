#pragma once

#include <profile/profile.h>

#include <git/changes.h>

#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace git
{
    class Client;
}

namespace codetools
{
    enum class SourceState
    {
        Same,
        Changed,   // since it was compiled: a line may be another one now
        Missing,   // not on this computer
        Unknown    // the PDB doesn't say what was compiled
    };

    // A profile can come from anyone, and name any path: one on a share (or a link to one) would send the user's Windows sign-in there, so
    // only files on a drive are looked at (docs/ide-mcp-security.md).
    bool mayRead(const std::filesystem::path& file);
    std::optional<std::string> readSource(const std::string& path);   // its bytes; nullopt also when it may not be read

    // Reads the file as it is on disk.
    SourceState sourceState(const profile::Profile::SourceFile& file);

    // Where the text a profile's program was compiled from can still be, besides the file itself.
    struct SourcePlaces
    {
        std::filesystem::path kept;           // the folder keepSources() filled; may be missing
        std::shared_ptr<git::Client> git;     // null: no repository
        std::string commit;                   // Profile::About::commit
    };
    // Its bytes as they were compiled, by the checksum the compiler took: from the disk, the kept copies, or the commit. Runs git and
    // reads files: for a worker.
    std::optional<std::string> compiledSource(const profile::Profile::SourceFile& file, const SourcePlaces& places);
    // Copies the sources (not the system's) that are still as they were compiled and that the commit doesn't have, so that their lines can
    // be found after the next edits. Without git, all of them. The folder is only made when there is one. How many it copied.
    std::size_t keepSources(const profile::Profile& profile, const SourcePlaces& places);

    // Where the lines of one text are in a later version of it. Lines are 1-based.
    class LineMap
    {
    public:
        LineMap() = default;   // nothing has changed
        LineMap(const std::wstring& before, const std::wstring& after);
        // nullopt: the line was changed or taken out.
        std::optional<std::size_t> now(std::size_t line) const;

    private:
        std::vector<git::LineChange> changes_;   // from `after` back to `before`
    };

    // How many lines files have. Remembers them, and reads one again only when it was written since. Not for two threads at once.
    class LineCounts
    {
    public:
        std::optional<std::size_t> of(const std::string& path);   // nullopt: it can't be read
        std::size_t filesRead() const { return filesRead_; }      // so far

    private:
        struct Known
        {
            std::filesystem::file_time_type written{};
            std::uintmax_t bytes = 0;
            std::size_t lines = 0;
        };
        std::map<std::string, Known> known_;
        std::size_t filesRead_ = 0;
    };
}
