#include "ProfileHostController.h"

#include "../ExplorerController.h"
#include "../McpPolicy.h"
#include "../git/GitController.h"
#include "../profile/ProfileCodeController.h"
#include "../profile/ProfileController.h"
#include "../profile/ProfileHeat.h"
#include "../profile/ProfileStore.h"

#include <git/changes.h>
#include <mcp/json.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <system_error>
#include <utility>
#include <vector>

using scripting::HostError;
using scripting::ProfileQuery;

namespace codetools
{
    namespace
    {
        constexpr const char* kExtension = ".ctprofile";
    }

    void ProfileHostController::beforeDestruction()
    {
        stopped_ = true;
        worker_.stop();
        newui::RunLoop::current().cancelPosts(this);
        newui::Controller::beforeDestruction();
    }

    ProfileHostController::Stamp ProfileHostController::stampOf(const std::filesystem::path& file)
    {
        std::error_code ec;
        Stamp stamp;
        stamp.written = std::filesystem::last_write_time(file, ec);
        stamp.bytes = std::filesystem::file_size(file, ec);
        return stamp;
    }

    std::filesystem::path ProfileHostController::find(const std::string& name) const
    {
        const std::vector<std::filesystem::path> kept = profiler_.kept();
        if (name.empty())
        {
            if (kept.empty())
            {
                throw HostError("no profile is kept for the open folder: the user makes one with Debug > Profile");
            }
            return kept.front();
        }
        for (const std::filesystem::path& file : kept)
        {
            if (name == file.filename().u8string() || name == file.stem().u8string() || ProfileFiles::keyOf(name) == ProfileFiles::keyOf(file.u8string()))
            {
                return file;
            }
        }
        std::filesystem::path file = std::filesystem::u8path(name);
        if (file.is_relative())
        {
            file = std::filesystem::u8path(explorer_.folder()) / file;
        }
        file = file.lexically_normal().make_preferred();
        // Lexically first: nothing outside the folder is looked at.
        std::error_code ec;
        if (explorer_.folder().empty() || !McpPolicy::isUnder(file.u8string(), explorer_.folder()) || !McpPolicy::resolvesUnder(file.u8string(), explorer_.folder()) ||
            file.extension() != kExtension || !std::filesystem::is_regular_file(file, ec))
        {
            throw HostError("there is no such profile: " + name + " (profile_list has those kept for the folder; a .ctprofile in it can be named too)");
        }
        return file;
    }

    TextNow ProfileHostController::textNow() const
    {
        std::map<std::string, newui::text::PieceTree> edited;
        for (auto& [path, text] : code_.textsInEditors())
        {
            edited.insert_or_assign(ProfileFiles::keyOf(path), text);
        }
        return [edited = std::move(edited), folder = explorer_.folder()](const std::string& path) -> SourceText {
            // A profile names any file it likes: only the folder's are read for a client, as read_document has it.
            if (!McpPolicy::isUnder(path, folder) || !McpPolicy::resolvesUnder(path, folder))
            {
                return { std::nullopt, "outside the open folder" };
            }
            if (const auto editor = edited.find(ProfileFiles::keyOf(path)); editor != edited.end())
            {
                return { newui::toWideString(editor->second.substring(0, editor->second.length())), {} };
            }
            const std::optional<std::string> bytes = readSource(path);
            std::wstring text;
            if (!bytes || !git::textOf(*bytes, text))
            {
                return { std::nullopt, bytes ? "not a text" : "not on this computer" };
            }
            return { std::move(text), {} };
        };
    }

    unsigned long long ProfileHostController::startProfileQuery(const ProfileQuery& query)
    {
        std::function<std::string()> work;
        if (query.kind == ProfileQuery::Kind::List)
        {
            work = [this, files = profiler_.kept(), recording = profiler_.recordingOf(0), read = read_]() {
                std::vector<ProfileSummary> list;
                std::map<std::filesystem::path, std::pair<Stamp, ProfileSummary>> known;
                for (const std::filesystem::path& file : files)
                {
                    if (stopped_)
                    {
                        break;
                    }
                    const Stamp stamp = stampOf(file);
                    const auto before = read->summaries.find(file);
                    ProfileSummary summary;
                    if (before != read->summaries.end() && before->second.first == stamp)
                    {
                        summary = before->second.second;
                    }
                    else
                    {
                        const std::string name = file.stem().u8string();
                        try
                        {
                            summary = summaryOf(name, profile::loadProfile(file));
                        }
                        catch (const std::exception& e)
                        {
                            summary.name = name;
                            summary.error = e.what();
                        }
                    }
                    known[file] = { stamp, summary };
                    list.push_back(std::move(summary));
                }
                read->summaries = std::move(known);
                return profileListText(list, recording);
            };
        }
        else
        {
            ProfileQuestion question;
            question.function = query.function;
            question.fromSeconds = query.fromSeconds;
            question.toSeconds = query.toSeconds;
            question.system = query.system;
            question.rows = query.rows;
            work = [this, file = find(query.profile), question, now = textNow(), git = git_.client(), read = read_]() {
                const Stamp stamp = stampOf(file);
                if (!read->profile || read->file != file || !(read->stamp == stamp) || read->profile->places().git != git)
                {
                    read->profile.reset();
                    auto loaded = std::make_shared<const profile::Profile>(profile::loadProfile(file));
                    SourcePlaces places{ ProfileStore::sourcesOf(file), git, loaded->about.commit };
                    read->profile.emplace(file.stem().u8string(), std::move(loaded), std::move(places));
                    read->file = file;
                    read->stamp = stamp;
                }
                return profileReport(*read->profile, question, now, &stopped_);
            };
        }
        while (answers_.size() >= kMaxAnswers)
        {
            answers_.erase(answers_.begin());
        }
        const unsigned long long id = ++lastId_;
        answers_[id];
        worker_.add([this, id, work = std::move(work), loop = &newui::RunLoop::current()]() {
            std::string text;
            try
            {
                text = work();
            }
            catch (const std::exception& e)
            {
                text = mcp::toJsonText(mcp::errorResult(e.what()));
            }
            loop->post(this, [this, id, text = std::move(text)]() {   // withdrawn by beforeDestruction()
                if (const auto it = answers_.find(id); it != answers_.end())
                {
                    it->second = text;
                }
            });
        });
        return id;
    }

    unsigned long long ProfileHostController::startProfiling(const scripting::ProfileStart& start)
    {
        return profiler_.startFor(start);
    }

    void ProfileHostController::stopProfiling()
    {
        if (!profiler_.recordingOf(0).running)
        {
            throw HostError("nothing is being recorded");
        }
        profiler_.stopRecording();
    }

    scripting::ProfileRecording ProfileHostController::profileRecording(unsigned long long id)
    {
        return profiler_.recordingOf(id);
    }

    bool ProfileHostController::profileReady(unsigned long long id)
    {
        const auto it = answers_.find(id);
        if (it == answers_.end())
        {
            throw HostError("there is no such question");
        }
        return !it->second.empty();
    }

    std::string ProfileHostController::profileAnswer(unsigned long long id)
    {
        if (!profileReady(id))
        {
            throw HostError("the profile hasn't been counted yet");
        }
        const std::string text = std::move(answers_.at(id));
        answers_.erase(id);
        return text;
    }
}
