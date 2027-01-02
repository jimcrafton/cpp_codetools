// find_references, rename_symbol, workspace_symbols and search_files (docs/feature-roadmap.md rows 21, 24 and 25): the
// editor's Find References and Rename, on a file open or not, Go to Symbol and Find in Files. The search runs off the UI thread, so the pipe's thread starts it there and polls for the answer.

#include "McpController.h"

#include "McpArgs.h"
#include "profile/ProfileReport.h"

#include <chrono>
#include <memory>
#include <thread>

namespace codetools
{
    mcp::JsonReply McpController::startSymbols(const std::string& name, const json5::value& args)
    {
        scripting::SymbolHost& symbols = *context_->hosts.symbols;
        const auto started = [](unsigned long long id) {
            mcp::ResultBuilder b;
            b.num("queryId", static_cast<double>(id));
            return b.finish();
        };
        const long long limit = argInt(args, "maxResults", 0);
        if (name == "workspace_symbols")
        {
            return started(symbols.startWorkspaceSymbols(argString(args, "query"), limit > 0 ? static_cast<std::size_t>(limit) : kSymbolsListed));
        }
        if (name == "search_files")
        {
            scripting::TextSearch search;
            search.text = argString(args, "text");
            search.matchCase = argBool(args, "matchCase", false);
            search.wholeWord = argBool(args, "wholeWord", false);
            search.regex = argBool(args, "regex", false);
            search.files = argString(args, "files");
            search.limit = limit > 0 ? static_cast<std::size_t>(limit) : search.limit;
            return started(symbols.startFileSearch(search));
        }
        scripting::SymbolQuery query;
        query.path = argString(args, "path");
        query.name = argString(args, "name");
        const long long line = argInt(args, "line", 0);
        const long long column = argInt(args, "column", 0);
        query.line = line > 0 ? static_cast<std::size_t>(line) : 0;
        query.column = column > 0 ? static_cast<std::size_t>(column) : 0;
        return started(name == "rename_symbol" ? symbols.startRename(query, argString(args, "newName")) : symbols.startReferences(query));
    }

    mcp::JsonReply McpController::startGit(const std::string& name, const json5::value& args)
    {
        using scripting::GitQuery;
        GitQuery query;
        query.kind = name == "git_status" ? GitQuery::Kind::Status
                     : name == "git_diff" ? GitQuery::Kind::Diff
                     : name == "git_log"  ? GitQuery::Kind::Log
                     : name == "git_blame" ? GitQuery::Kind::Blame
                                           : GitQuery::Kind::Commit;
        const auto number = [&args](const char* key, std::size_t otherwise) {
            const long long value = argInt(args, key, 0);
            return value > 0 ? static_cast<std::size_t>(value) : otherwise;
        };
        query.path = argString(args, "path");
        query.staged = argBool(args, "staged", false);
        query.maxChars = number("maxChars", query.maxChars);
        query.count = number("count", query.count);
        query.line = number("line", 0);
        query.message = argString(args, "message");
        query.all = argBool(args, "all", false);
        if (query.kind == GitQuery::Kind::Commit)
        {
            const std::vector<std::string> files = context_->hosts.git->commitPlan(query.message, query.all).files;
            if (allowed_ == nullptr || allowed_->kind != Ask::Commit || allowed_->files != files)
            {
                return mcp::errorResult("other files have changed since the user was asked: nothing was committed");
            }
        }
        mcp::ResultBuilder b;
        b.num("queryId", static_cast<double>(context_->hosts.git->startGit(query)));
        return b.finish();
    }

    mcp::JsonReply McpController::startProfileQuery(const std::string& name, const json5::value& args)
    {
        scripting::ProfileQuery query;
        if (name == "profile_report")
        {
            query.kind = scripting::ProfileQuery::Kind::Report;
            query.profile = argString(args, "profile");
            query.function = argString(args, "function");
            const auto seconds = [&args](const char* key) {
                const json5::value value = mcp::jget(args, key);
                return value.is_number() ? std::optional<double>(value.get<double>()) : std::nullopt;
            };
            query.fromSeconds = seconds("fromSeconds");
            query.toSeconds = seconds("toSeconds");
            query.system = argBool(args, "system", false);
            const long long rows = argInt(args, "rows", 0);
            query.rows = rows > 0 ? static_cast<std::size_t>(rows) : query.rows;
        }
        mcp::ResultBuilder b;
        b.num("queryId", static_cast<double>(context_->hosts.profiles->startProfileQuery(query)));
        return b.finish();
    }

    mcp::JsonReply McpController::startProfile(const json5::value& args)
    {
        scripting::ProfileStart start;
        start.target = argString(args, "target");
        start.anyway = argBool(args, "anyway", false);
        start.client = true;
        const unsigned long long id = context_->hosts.profiles->startProfiling(start);
        showStatus("records a profile" + (start.target.empty() ? std::string() : " of " + start.target));
        return mcp::ResultBuilder().num("recordingId", static_cast<double>(id)).finish();
    }

    mcp::JsonReply McpController::stopProfile()
    {
        scripting::ProfileHost& profiles = *context_->hosts.profiles;
        const scripting::ProfileRecording recording = profiles.profileRecording(0);
        if (recording.running && !recording.client)
        {
            return mcp::errorResult("profile_start didn't start this recording, so only the user stops it (Debug > Stop Profiling)");
        }
        profiles.stopProfiling();
        return mcp::ResultBuilder().num("recordingId", static_cast<double>(recording.id)).finish();
    }

    mcp::JsonReply McpController::profileResult(unsigned long long id, long long waitSeconds)
    {
        waitSeconds = waitSeconds < 0 ? 0 : waitSeconds > kMaxScriptWaitSeconds ? kMaxScriptWaitSeconds : waitSeconds;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(waitSeconds);
        while (true)
        {
            // Shared: a wait that is given up leaves its task behind.
            struct Now
            {
                scripting::ProfileRecording recording;
                std::string error;
            };
            const auto now = std::make_shared<Now>();
            if (!waitOnUi([this, now, id]() {
                    try
                    {
                        now->recording = context_->hosts.profiles->profileRecording(id);
                    }
                    catch (const std::exception& e)
                    {
                        now->error = e.what();
                    }
                }))
            {
                return mcp::errorResult(closing_ ? "codetools is closing" : "the IDE did not answer in time (a dialog may be open)");
            }
            if (!now->error.empty())
            {
                return mcp::errorResult(now->error);
            }
            if (now->recording.running && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(kClassEditPollMs));
                continue;
            }
            mcp::ResultBuilder b(now->recording.error.empty());
            addRecording(b, now->recording);
            if (now->recording.running)
            {
                b.str("note", "not over yet: profile_list with waitSeconds waits for its end, profile_stop ends the recording and makes the profile");
            }
            return b.finish();
        }
    }

    void McpController::checkCommit(PermissionRequest& request, const json5::value& args)
    {
        const std::string message = argString(args, "message");
        const scripting::GitCommitPlan plan = context_->hosts.git->commitPlan(message, argBool(args, "all", false));
        request.kind = Ask::Commit;
        request.path = plan.branch;
        request.files = plan.files;
        const std::string count = std::to_string(plan.files.size()) + (plan.files.size() == 1 ? " file" : " files");
        request.question = "commit " + count + " to " + plan.branch + "; the repository's hooks run.";
        std::string shown = message;
        for (char& c : shown)
        {
            c = c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
        }
        request.details.push_back("Message: \"" + shown + "\". Files:");
        for (std::size_t i = 0; i < plan.files.size(); ++i)
        {
            request.details.push_back(plan.files[i] + (i + 1 < plan.files.size() ? "," : "."));
        }
    }

    mcp::JsonReply McpController::renameAnswer(unsigned long long id)
    {
        const scripting::SymbolRenameResult done = context_->hosts.symbols->applyRename(id, "Claude");
        showStatus(done.edit.undo);
        mcp::ResultBuilder b;
        b.str("summary", done.edit.operations.front()).str("undo", done.edit.undo).num("editId", static_cast<double>(done.edit.id));
        b.beginArray("files");
        for (const std::string& file : done.edit.files)
        {
            b.str("", file);
        }
        b.end().beginArray("notes");
        for (const std::string& note : done.notes)
        {
            b.str("", note);
        }
        b.end();
        return b.finish();
    }

    mcp::JsonReply McpController::finishSymbols(const std::string& name, const json5::value& args, mcp::JsonReply started)
    {
        const json5::value idValue = mcp::jget(started.doc(), "queryId");
        if (!mcp::jget(started.doc(), "ok").get_bool(false) || !idValue.is_number())
        {
            return started;
        }
        // Shared with the UI thread's task, which may still run after a wait here was given up.
        struct Answer
        {
            bool ready = false;
            std::string text;
        };
        const auto answer = std::make_shared<Answer>();
        const auto id = static_cast<unsigned long long>(idValue.get<double>());
        const mcp::ClientProcess* client = mcp::PipeServer::callingClient();
        const bool git = name.rfind("git_", 0) == 0;
        const bool profile = name.rfind("profile_", 0) == 0;
        const auto look = [this, answer, id, git, profile, name, caller = callerName(), pid = client != nullptr ? client->pid : 0ul]() {
            const scripting::IdeHosts& hosts = context_->hosts;
            if (!(git ? hosts.git->gitReady(id) : profile ? hosts.profiles->profileReady(id) : hosts.symbols->symbolReady(id)))
            {
                return;
            }
            currentCaller_ = caller;   // as runOnUi(): the edits are this client's
            currentPid_ = pid;
            inToolCall_ = true;
            try
            {
                answer->text = git                       ? hosts.git->gitAnswer(id)
                               : profile                 ? hosts.profiles->profileAnswer(id)
                               : name == "rename_symbol" ? mcp::toJsonText(renameAnswer(id))
                                                         : hosts.symbols->answer(id);
            }
            catch (const std::exception& e)
            {
                answer->text = mcp::toJsonText(mcp::errorResult(e.what()));
            }
            inToolCall_ = false;
            answer->ready = true;
        };
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kSymbolWaitSeconds);
        while (true)
        {
            if (!waitOnUi(look))
            {
                return mcp::errorResult("the IDE did not answer in time (a dialog may be open)");
            }
            if (answer->ready)
            {
                break;
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                if (git)
                {
                    return mcp::errorResult("git was still running after " + std::to_string(kSymbolWaitSeconds) + " seconds");
                }
                if (profile)
                {
                    return mcp::errorResult("the profile was still being counted after " + std::to_string(kSymbolWaitSeconds) + " seconds");
                }
                return mcp::errorResult("the search was still running after " + std::to_string(kSymbolWaitSeconds) + " seconds; nothing was changed");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(kSymbolPollMs));
        }
        mcp::JsonReply reply;
        json5::from_string(answer->text, reply.doc());
        const bool ok = mcp::jget(reply.doc(), "ok").get_bool(false);
        return name == "rename_symbol" && ok ? withEditChecks(args, reply, {"summary", "undo"}, {"files", "notes"}) : std::move(reply);
    }
}
