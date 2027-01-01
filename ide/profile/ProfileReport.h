#pragma once

#include "ProfileSource.h"

#include <profile/aggregate.h>
#include <profile/profile.h>
#include <scripting/idehosts.h>

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace mcp
{
    class ResultBuilder;
}

// What Claude and Python are told of a profile (docs/profiler-plan.md, PF-4): JSON text, as the profile_* tools answer it. No window, any
// thread.
namespace codetools
{
    struct ProfileQuestion
    {
        static constexpr std::size_t kRows = 20;       // unless asked otherwise
        static constexpr std::size_t kMostRows = 200;
        std::string function;                          // "": the whole program
        std::optional<double> fromSeconds;             // since the first sample
        std::optional<double> toSeconds;
        bool system = false;                           // system code on its own, else its time is that of what called it
        std::size_t rows = kRows;                      // of each list
    };

    // The text of a source file as it is now, in its editor or on disk, or why it isn't read.
    struct SourceText
    {
        std::optional<std::wstring> text;
        std::string why;   // "outside the open folder"
    };
    using TextNow = std::function<SourceText(const std::string& path)>;

    // A profile with the call trees made of it. Not for two threads at once.
    class ReportedProfile
    {
    public:
        ReportedProfile(std::string name, std::shared_ptr<const profile::Profile> profile, SourcePlaces places)
            : name_(std::move(name)), profile_(std::move(profile)), places_(std::move(places)) {}
        const std::string& name() const { return name_; }
        const profile::Profile& profile() const { return *profile_; }
        const SourcePlaces& places() const { return places_; }
        // Inlined functions are on their own. nullptr: `cancelled` became true.
        const profile::CallTree* tree(bool hideSystem, const std::atomic<bool>* cancelled);

    private:
        std::string name_;
        std::shared_ptr<const profile::Profile> profile_;
        SourcePlaces places_;
        std::map<bool, std::unique_ptr<const profile::CallTree>> trees_;
    };

    // Lines are where they are in textNow()'s text. Of a source for which that gives none, nothing is read at all.
    std::string profileReport(ReportedProfile& reported, const ProfileQuestion& question, const TextNow& textNow, const std::atomic<bool>* cancelled = nullptr);

    // A kept profile for the list.
    struct ProfileSummary
    {
        std::string name;    // its file's
        std::string error;   // why it can't be read, then the rest is empty
        profile::Profile::About about;
        std::size_t samples = 0;
        double seconds = 0;
    };
    ProfileSummary summaryOf(const std::string& name, const profile::Profile& profile);
    // `recording`: the one that is being made or was made last, if there is one.
    std::string profileListText(const std::vector<ProfileSummary>& profiles, const scripting::ProfileRecording& recording = {});
    void addRecording(mcp::ResultBuilder& b, const scripting::ProfileRecording& recording);   // its members
}
