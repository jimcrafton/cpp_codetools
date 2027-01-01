#pragma once

#include "../WorkerThread.h"
#include "../profile/ProfileReport.h"

#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace codetools
{
    class ExplorerController;
    class GitController;
    class ProfileCodeController;
    class ProfileController;

    // The open folder's CPU profiles for MCP and Python. Read and counted on a thread of its own; no Profile tab is needed.
    // Base: newui::Controller. Owner: the root view (createOwned).
    class ProfileHostController : public newui::Controller, public scripting::ProfileHost
    {
    public:
        static constexpr std::size_t kMaxAnswers = 20;   // kept until asked for

        ProfileHostController(ProfileController& profiler, ProfileCodeController& code, ExplorerController& explorer, GitController& git)
            : profiler_(profiler), code_(code), explorer_(explorer), git_(git) {}

        unsigned long long startProfileQuery(const scripting::ProfileQuery& query) override;
        bool profileReady(unsigned long long id) override;
        std::string profileAnswer(unsigned long long id) override;
        unsigned long long startProfiling(const scripting::ProfileStart& start) override;
        void stopProfiling() override;
        scripting::ProfileRecording profileRecording(unsigned long long id) override;

    protected:
        void beforeDestruction() override;

    private:
        // A file as it was when it was read.
        struct Stamp
        {
            std::filesystem::file_time_type written{};
            std::uintmax_t bytes = 0;
            bool operator==(const Stamp& other) const { return written == other.written && bytes == other.bytes; }
        };
        // On the worker only.
        struct Read
        {
            std::map<std::filesystem::path, std::pair<Stamp, ProfileSummary>> summaries;
            std::filesystem::path file;   // the last one that was reported
            Stamp stamp;
            std::optional<ReportedProfile> profile;
        };

        // The file that is meant; throws HostError for one that isn't kept and isn't in the open folder.
        std::filesystem::path find(const std::string& name) const;
        static Stamp stampOf(const std::filesystem::path& file);
        // What is now in the editors and, in the open folder only, on disk.
        TextNow textNow() const;

        ProfileController& profiler_;
        ProfileCodeController& code_;
        ExplorerController& explorer_;
        GitController& git_;
        std::map<unsigned long long, std::string> answers_;   // "": not there yet
        unsigned long long lastId_ = 0;
        std::shared_ptr<Read> read_ = std::make_shared<Read>();
        std::atomic<bool> stopped_{ false };
        WorkerThread worker_;
    };
}
