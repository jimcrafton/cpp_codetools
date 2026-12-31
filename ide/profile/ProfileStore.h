#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace codetools
{
    // The folder an opened folder's CPU profiles are kept in: <private state>\profiles (WorkspaceController::privateFolder).
    //   2026-12-30 14-05-09 tiny.ctprofile   one for each recording; the newest kKept stay
    //   2026-12-30 14-05-09 tiny.sources\    copies of what it was compiled from and no commit has (keepSources); goes with it
    //   latest.diagsession                   the newest one's raw recording
    //   recording-<id>\                      what one being made works in
    // A file with another name is the user's own and is left alone.
    class ProfileStore
    {
    public:
        static constexpr std::size_t kKept = 20;
        static constexpr const char* kWorkPrefix = "recording-";

        ProfileStore() = default;
        explicit ProfileStore(std::filesystem::path folder) : folder_(std::move(folder)) {}

        const std::filesystem::path& folder() const { return folder_; }
        // A name nothing has yet, for a recording of `program` (its exe) started at `at`.
        std::filesystem::path newFile(const std::filesystem::path& program, std::chrono::system_clock::time_point at) const;
        // The folder for the sources of a profile, kept here or not.
        static std::filesystem::path sourcesOf(const std::filesystem::path& file);
        std::filesystem::path raw() const { return folder_ / "latest.diagsession"; }
        // The kept profiles, newest first.
        std::vector<std::filesystem::path> files() const;
        // Removes the profiles past the newest kKept, sources without their profile, and work folders a day old, which a crash left.
        void tidy() const;

    private:
        std::filesystem::path folder_;
    };
}
