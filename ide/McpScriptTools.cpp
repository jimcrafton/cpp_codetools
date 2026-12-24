// run_script, script_status and script_cancel: Python scripts of the open folder, each run allowed by the user first
// (docs/ide-mcp-security.md, "Scripts").

#include "McpController.h"

#include "DocumentsController.h"
#include "ExplorerController.h"
#include "McpArgs.h"
#include "McpPolicy.h"
#include "StateFile.h"
#include "hosts/DocumentLookup.h"

#include <DocumentTabs.h>
#include <NativeEditor.h>

#include <newui/utils.h>

#include <chrono>
#include <filesystem>
#include <thread>

namespace codetools
{
    using scripting::HostError;

    std::vector<std::string> McpController::scriptArguments(const json5::value& args)
    {
        std::vector<std::string> result;
        const json5::value list = mcp::jget(args, "args");
        if (list.is_null())
        {
            return result;
        }
        if (!list.is_array())
        {
            throw HostError("args must be an array of strings");
        }
        for (const json5::value item : json5::array_view(list))
        {
            if (!item.is_string())
            {
                throw HostError("args must be an array of strings");
            }
            result.push_back(item.get_c_str());
        }
        if (!result.empty() && mcp::valueText(list).size() > kMaxScriptArgsChars)
        {
            throw HostError("args are too long to show the user (at most " + std::to_string(kMaxScriptArgsChars) + " characters)");
        }
        return result;
    }

    // The text on disk, which is also what the editor shows when the file is open.
    std::string McpController::scriptText(const std::string& path) const
    {
        const CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        const std::size_t index = codetools::tabIndexOf(tabs, path);
        if (index != static_cast<std::size_t>(-1) && tabs.editorAt(index) != nullptr && tabs.editorAt(index)->isDirty())
        {
            throw HostError(path + " has unsaved edits: save it first (save_document)");
        }
        std::error_code ec;
        const std::filesystem::path file = std::filesystem::u8path(path);
        if (!std::filesystem::is_regular_file(file, ec))
        {
            throw HostError("no such file: " + path);
        }
        if (std::filesystem::file_size(file, ec) > kMaxScriptBytes || ec)
        {
            throw HostError(path + " is too large to run as a script");
        }
        std::string text;
        if (!statefile::read(file, text))
        {
            throw HostError("cannot read " + path);
        }
        return text;
    }

    void McpController::checkScript(PermissionRequest& request, const json5::value& args)
    {
        request.kind = Ask::Script;
        const std::filesystem::path given = std::filesystem::u8path(argString(args, "path"));
        const std::filesystem::path folder = std::filesystem::u8path(explorer_.folder());
        if (explorer_.folder().empty())
        {
            throw HostError("no folder is open, so there is no script to run");
        }
        const std::filesystem::path file = (given.is_absolute() ? given : folder / given).lexically_normal();
        request.path = file.u8string();
        if (newui::toLowerCase(file.extension().u8string()) != ".py" || !McpPolicy::resolvesUnder(request.path, explorer_.folder()))
        {
            throw HostError("run_script runs .py files under the open folder only, not " + request.path);
        }
        if (context_->hosts.scripts->scriptRunning())
        {
            throw HostError("a script is already running");
        }
        request.script = scriptText(request.path);
        const std::vector<std::string> arguments = scriptArguments(args);
        request.scriptArgs = arguments.empty() ? std::string() : mcp::valueText(mcp::jget(args, "args"));
        // In view, for the user to read before answering.
        if (context_->documents->open(file.wstring()) == nullptr)
        {
            throw HostError("could not open " + request.path + " to show it to the user");
        }
    }

    mcp::JsonReply McpController::startScript(const PermissionRequest& request)
    {
        try
        {
            if (scriptText(request.path) != request.script)
            {
                throw HostError(request.path + " changed while the user was being asked: it was not run");
            }
            json5::document args;
            json5::from_string(request.argsText, args);
            scriptRun_ = context_->hosts.scripts->startScript(request.path, request.script, scriptArguments(args));
            showStatus("ran " + request.path);
            return mcp::ResultBuilder().num("runId", static_cast<double>(scriptRun_)).finish();
        }
        catch (const std::exception& e)
        {
            return mcp::errorResult(e.what());
        }
    }

    // On the pipe thread, where waiting holds nobody up.
    mcp::JsonReply McpController::scriptResult(long long waitSeconds, long long maxChars)
    {
        waitSeconds = waitSeconds < 0 ? 0 : waitSeconds > kMaxScriptWaitSeconds ? kMaxScriptWaitSeconds : waitSeconds;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(waitSeconds);
        while (true)
        {
            // Shared: a wait that is given up leaves its task behind.
            const auto run = std::make_shared<std::optional<scripting::ScriptRun>>();
            const auto started = std::make_shared<bool>(false);
            if (!waitOnUi([this, run, started]() {
                    *started = scriptRun_ != 0;
                    *run = context_->hosts.scripts->scriptRun(scriptRun_);
                }))
            {
                return mcp::errorResult(closing_ ? "codetools is closing" : "the IDE did not answer in time (a dialog may be open)");
            }
            if (!*run)
            {
                return mcp::errorResult(*started ? "the script's result is gone: another script has run since" : "run_script has not run a script yet");
            }
            const scripting::ScriptRun& now = **run;
            if (now.running && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(kClassEditPollMs));
                continue;
            }
            std::size_t from = maxChars > 0 && now.output.size() > static_cast<std::size_t>(maxChars) ? now.output.size() - static_cast<std::size_t>(maxChars)
                                                                                                    : 0;
            while (from < now.output.size() && (static_cast<unsigned char>(now.output[from]) & 0xC0u) == 0x80u)
            {
                ++from;   // not inside a UTF-8 character
            }
            mcp::ResultBuilder b;
            b.str("path", now.file).boolean("running", now.running);
            if (now.running)
            {
                b.str("note", "still running: script_status with waitSeconds waits for it, script_cancel stops it");
            }
            else
            {
                b.boolean("succeeded", now.succeeded).boolean("cancelled", now.cancelled);
            }
            if (!now.error.empty())
            {
                b.str("error", now.error);
            }
            if (from > 0)
            {
                b.num("skippedBytes", static_cast<double>(from));
            }
            return b.str("output", now.output.substr(from)).finish();
        }
    }

    mcp::JsonReply McpController::cancelScript()
    {
        const std::optional<scripting::ScriptRun> run = context_->hosts.scripts->scriptRun(scriptRun_);
        const bool running = run && run->running;
        if (running)
        {
            context_->hosts.scripts->cancelScript(scriptRun_);   // only what run_script started
        }
        return mcp::ResultBuilder().boolean("wasRunning", running).finish();
    }
}
