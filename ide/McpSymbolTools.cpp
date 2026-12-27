// find_references, rename_symbol, workspace_symbols and search_files (docs/feature-roadmap.md rows 21, 24 and 25): the
// editor's Find References and Rename, on a file open or not, Go to Symbol and Find in Files. The search runs off the UI thread, so the pipe's thread starts it there and polls for the answer.

#include "McpController.h"

#include "McpArgs.h"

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
        const auto look = [this, answer, id, name, caller = callerName(), pid = client != nullptr ? client->pid : 0ul]() {
            if (!context_->hosts.symbols->symbolReady(id))
            {
                return;
            }
            currentCaller_ = caller;   // as runOnUi(): the edits are this client's
            currentPid_ = pid;
            inToolCall_ = true;
            try
            {
                answer->text = name == "rename_symbol" ? mcp::toJsonText(renameAnswer(id)) : context_->hosts.symbols->answer(id);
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
