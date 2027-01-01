#include "GitHostController.h"

#include "../ExplorerController.h"
#include "../McpPolicy.h"
#include "../git/GitController.h"
#include "../git/GitModel.h"

#include <git/status.h>
#include <mcp/json.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <ctime>
#include <filesystem>

using scripting::GitQuery;
using scripting::HostError;

namespace codetools
{
    namespace
    {
        std::string failed(const std::string& what, const git::Output& output)
        {
            const std::string why = !output.err.empty() ? output.err : output.out;
            return mcp::toJsonText(mcp::errorResult(what + " failed: " + (why.empty() ? "git ended with code " + std::to_string(output.exitCode) : why)));
        }

        std::string dateText(std::int64_t time)
        {
            const std::time_t at = static_cast<std::time_t>(time);
            std::tm local{};
            char text[32] = "";
            if (::localtime_s(&local, &at) == 0)
            {
                std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &local);
            }
            return text;
        }

        bool isIn(const std::string& file, const std::string& folder)
        {
            return folder.empty() || file == folder || file.rfind(folder + "/", 0) == 0;
        }

        std::vector<std::string> limited(std::vector<std::string> args, const std::string& path)
        {
            args.insert(args.begin(), "--literal-pathspecs");
            args.push_back("--");
            args.push_back(path.empty() ? "." : path);
            return args;
        }

        std::string statusText(const git::Status& status, const std::string& folder)
        {
            mcp::ResultBuilder b;
            b.str("branch", status.branch).str("commit", status.commit).str("upstream", status.upstream);
            b.num("ahead", static_cast<double>(status.ahead)).num("behind", static_cast<double>(status.behind));
            std::size_t count = 0;
            b.beginArray("files");
            for (const git::StatusEntry& entry : status.entries)
            {
                if (entry.ignored || !isIn(entry.path, folder) || ++count > GitHostController::kMaxEntries)
                {
                    continue;
                }
                b.beginObject();
                b.str("path", entry.path).str("state", git::stateName(entry.state())).boolean("staged", entry.isStaged()).boolean("unstaged", entry.isUnstaged());
                if (!entry.oldPath.empty())
                {
                    b.str("was", entry.oldPath);
                }
                b.end();
            }
            b.end().num("count", static_cast<double>(count));
            return mcp::toJsonText(b.finish());
        }

        std::string diffText(const std::string& diff, std::size_t most)
        {
            std::size_t end = diff.size() > most ? most : diff.size();
            while (end > 0 && end < diff.size() && (static_cast<unsigned char>(diff[end]) & 0xC0) == 0x80)
            {
                --end;
            }
            return mcp::toJsonText(mcp::ResultBuilder().str("diff", diff.substr(0, end)).boolean("cut", end < diff.size()).finish());
        }

        std::string logText(const std::string& output)
        {
            mcp::ResultBuilder b;
            b.beginArray("commits");
            for (const git::LogEntry& entry : git::parseLog(output))
            {
                b.beginObject();
                b.str("commit", entry.commit).str("author", entry.author).str("date", dateText(entry.time)).str("subject", entry.subject);
                b.end();
            }
            b.end();
            return mcp::toJsonText(b.finish());
        }

        std::string blameText(const std::string& output)
        {
            const std::vector<git::BlameLine> lines = git::parseBlame(output);
            if (lines.empty())
            {
                return mcp::toJsonText(mcp::errorResult("git says nothing about that line"));
            }
            const git::BlameLine& line = lines.front();
            const bool committed = line.commit.find_first_not_of('0') != std::string::npos;
            mcp::ResultBuilder b;
            b.boolean("committed", committed);
            if (committed)
            {
                b.str("commit", line.commit).str("author", line.author).str("date", dateText(line.time)).str("summary", line.summary);
            }
            return mcp::toJsonText(b.finish());
        }
    }

    void GitHostController::beforeDestruction()
    {
        newui::RunLoop::current().cancelPosts(this);
        newui::Controller::beforeDestruction();
    }

    void GitHostController::needRepository() const
    {
        // Claude and scripts run nothing on a host.
        if (const std::string host = git_.hostName(); !host.empty())
        {
            throw HostError("git runs on " + host + " for this folder, and only the user can use it there");
        }
        if (!git_.model().ready() || git_.client() == nullptr)
        {
            throw HostError(git_.model().note().empty() ? "git's status hasn't been read yet" : git_.model().note());
        }
    }

    std::string GitHostController::folderPath() const
    {
        return git_.model().relative(explorer_.folder());
    }

    std::string GitHostController::relativePath(const std::string& path) const
    {
        std::filesystem::path file = std::filesystem::u8path(path);
        if (file.is_relative())
        {
            file = std::filesystem::u8path(explorer_.folder()) / file;
        }
        const std::string full = file.lexically_normal().make_preferred().u8string();
        // Lexically first: nothing outside the folder is looked at.
        const std::string relative = McpPolicy::isUnder(full, explorer_.folder()) && McpPolicy::resolvesUnder(full, explorer_.folder())
            ? git_.model().relative(full) : std::string();
        if (relative.empty())
        {
            throw HostError("not a file in the open folder and its repository: " + path);
        }
        return relative;
    }

    unsigned long long GitHostController::startGit(const GitQuery& query)
    {
        needRepository();
        const std::string folder = folderPath();
        const std::string path = query.path.empty() ? folder : relativePath(query.path);
        if (query.kind == GitQuery::Kind::Blame && (query.path.empty() || query.line == 0))
        {
            throw HostError("say which line: a path and a line, from 1");
        }
        while (questions_.size() >= kMaxAnswers)
        {
            questions_.erase(questions_.begin());
        }
        const unsigned long long id = ++lastId_;
        questions_[id].client = git_.client();
        if (query.kind == GitQuery::Kind::Commit)
        {
            try
            {
                startCommit(id, query);
            }
            catch (...)
            {
                questions_.erase(id);
                throw;
            }
            return id;
        }
        if (query.kind == GitQuery::Kind::Status)
        {
            // Into the model too: a commit asked for next is checked against what this answers.
            git_.readStatusNow(this, [this, id, folder](const git::Output& output, const git::Status* status) {
                answer(id, status != nullptr ? statusText(*status, folder) : failed("git status", output));
            });
            return id;
        }
        git_.read<std::string>(this, [query, path, folder](git::Client& client) {
            const std::string line = std::to_string(query.line);
            switch (query.kind)
            {
            case GitQuery::Kind::Diff:
            {
                std::vector<std::string> args = git::diffArguments();
                if (query.staged)
                {
                    args.push_back("--cached");
                }
                const git::Output output = client.query(limited(args, path));
                return output.ok() ? diffText(output.out, query.maxChars) : failed("git diff", output);
            }
            case GitQuery::Kind::Log:
            {
                const std::size_t count = query.count == 0 ? 1 : query.count > kMaxLog ? kMaxLog : query.count;
                const git::Output output = client.query(limited(git::logArguments(count), path));
                return output.ok() ? logText(output.out) : failed("git log", output);
            }
            default:
            {
                const git::Output output = client.query({ "blame", "--porcelain", "--no-textconv", "-L", line + "," + line, "--", path });
                return output.ok() ? blameText(output.out) : failed("git blame", output);
            }
            }
        }, [this, id](std::string text) { answer(id, text); });
        return id;
    }

    scripting::GitCommitPlan GitHostController::commitPlan(const std::string& message, bool all)
    {
        needRepository();
        if (message.find_first_not_of(" \t\r\n") == std::string::npos)
        {
            throw HostError("message is missing");
        }
        const git::Status& status = git_.model().status();
        const std::string folder = folderPath();
        scripting::GitCommitPlan plan;
        plan.branch = git_.model().branchText();
        for (const git::StatusEntry& entry : status.entries)
        {
            if (entry.ignored || (!entry.isStaged() && !(all && isIn(entry.path, folder))))
            {
                continue;
            }
            if (entry.conflicted)
            {
                throw HostError("a conflict isn't resolved yet: " + entry.path);
            }
            plan.files.push_back(std::string(git::stateName(entry.isStaged() ? entry.stagedState() : entry.unstagedState())) + " " + entry.path);
        }
        if (plan.files.empty())
        {
            throw HostError(all ? "there is nothing to commit" : "nothing is staged: all commits every change in the open folder");
        }
        return plan;
    }

    void GitHostController::startCommit(unsigned long long id, const GitQuery& query)
    {
        commitPlan(query.message, query.all);   // throws when there is nothing to
        const std::string folder = folderPath();
        GitAction action;
        action.name = "Commit";
        if (query.all)
        {
            action.steps.push_back({ limited({ "add", "-A" }, folder) });
        }
        action.steps.push_back({ { "commit", "-F", "-" }, query.message + "\n" });
        const bool started = git_.act(std::move(action), [this, id](bool ok, const std::string& message) {
            if (!ok)
            {
                answer(id, mcp::toJsonText(mcp::errorResult("git didn't commit: " + message)));
                return;
            }
            git_.read<std::string>(this, [](git::Client& client) {
                const git::Output output = client.query(git::logArguments(1));
                const std::vector<git::LogEntry> made = git::parseLog(output.out);
                return mcp::toJsonText(made.empty() ? mcp::errorResult("committed, but the commit can't be read")
                                                    : mcp::ResultBuilder().str("commit", made.front().commit).str("subject", made.front().subject).finish());
            }, [this, id](std::string text) { answer(id, text); });
        });
        if (!started)
        {
            throw HostError("git is busy with another command");
        }
    }

    void GitHostController::answer(unsigned long long id, const std::string& text)
    {
        const auto it = questions_.find(id);
        if (it != questions_.end())
        {
            it->second.answer = text;
        }
    }

    bool GitHostController::gitReady(unsigned long long id)
    {
        const auto it = questions_.find(id);
        if (it == questions_.end())
        {
            throw HostError("there is no such question");
        }
        if (it->second.answer.empty() && it->second.client != git_.client())
        {
            questions_.erase(it);
            throw HostError("the folder was closed before git answered");
        }
        return !it->second.answer.empty();
    }

    std::string GitHostController::gitAnswer(unsigned long long id)
    {
        if (!gitReady(id))
        {
            throw HostError("git hasn't answered yet");
        }
        const std::string text = questions_.at(id).answer;
        questions_.erase(id);
        return text;
    }
}
