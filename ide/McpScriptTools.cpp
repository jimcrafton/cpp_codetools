// run_script, script_status and script_cancel: Python scripts of the open folder, each run allowed by the user first
// (docs/ide-mcp-security.md, "Scripts").

#include "McpController.h"

#include "DocumentsController.h"
#include "ExplorerController.h"
#include "McpArgs.h"
#include "McpPolicy.h"
#include "StateFile.h"
#include "hosts/DocumentLookup.h"
#include "scripting/ScriptScope.h"

#include <DocumentTabs.h>
#include <NativeEditor.h>

#include <scripting/scriptmodule.h>

#include <newui/controls.h>
#include <newui/frame.h>
#include <newui/rootview.h>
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

    std::map<std::string, std::wstring> McpController::unsavedTexts() const
    {
        std::map<std::string, std::wstring> texts;
        const CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            CodeToolsVsix::NativeEditor* editor = tabs.editorAt(i);
            if (editor != nullptr && editor->isDirty())
            {
                editor->documentText(texts[pathKey(tabs.pathAt(i))]);
            }
        }
        return texts;
    }

    std::vector<McpController::ScriptModule> McpController::importable(const std::string& script) const
    {
        const std::map<std::string, std::wstring> unsaved = unsavedTexts();
        std::vector<ScriptModule> modules;
        for (scripting::ScriptFile& file : scriptModules(script))
        {
            const std::string key = pathKey(newui::utf8ToWide(file.path));
            ScriptModule module;
            module.file = std::move(file);
            if (const auto found = unsaved.find(key); found != unsaved.end())
            {
                module.unsaved = found->second;
            }
            module.named = module.unsaved.has_value() || mcpTouched_.count(key) != 0;
            modules.push_back(std::move(module));
        }
        return modules;
    }

    bool McpController::mcpScriptCalls() const
    {
        if (scriptRun_ == 0 || !scripting::scriptCallRunning())
        {
            return false;
        }
        const std::optional<scripting::ScriptRun> run = context_->hosts.scripts->scriptRun(scriptRun_);
        return run && run->running;
    }

    std::string McpController::nameModules(const PermissionRequest& request)
    {
        const std::filesystem::path folder = std::filesystem::u8path(request.path).parent_path();
        std::vector<std::string> names;
        for (const ScriptModule& module : request.modules)
        {
            if (module.named)
            {
                names.push_back(std::filesystem::u8path(module.file.path).lexically_relative(folder).u8string() +
                                (module.unsaved ? " (unsaved edits)" : ""));
            }
        }
        requestFiles_->setVisible(!names.empty());
        detailsStyle().setWordWrap(false);
        requestFiles_->setDesiredSize(newui::Size(requestFiles_->desiredSize().width, kRequestRowHeight));
        requestFilesText_->setDesiredSize(newui::Size(requestFilesText_->desiredSize().width, 20.0f));
        if (names.empty())
        {
            return {};
        }
        const auto fit = [](auto& view, const std::string& text, float padding) {
            view.setText(text);
            view.setDesiredSize(newui::Size(view.style().resolvedFont().measureText(text).width + padding, view.desiredSize().height));
        };
        const std::string count = names.size() == 1 ? "It can import a file" : "It can import " + std::to_string(names.size()) + " files";
        const std::string why = count + " changed by an MCP client or with unsaved edits:";
        fit(*requestFilesText_, why, 12.0f);
        for (std::size_t i = 0; i < requestFileButtons_.size(); ++i)
        {
            requestFileButtons_[i]->setVisible(i < names.size());
            if (i < names.size())
            {
                std::wstring name = newui::utf8ToWide(names[i]);
                if (name.size() > kMaxNamedFileChars)
                {
                    name = L"..." + name.substr(name.size() - kMaxNamedFileChars);   // the end has the file's name
                }
                fit(*requestFileButtons_[i], newui::wideToUtf8(name), 24.0f);
            }
        }
        const std::size_t more = names.size() > requestFileButtons_.size() ? names.size() - requestFileButtons_.size() : 0;
        requestFilesMore_->setVisible(more > 0);
        fit(*requestFilesMore_, "and " + std::to_string(more) + " more, listed in Output", 12.0f);
        std::string all = " " + why;
        for (std::size_t i = 0; i < names.size(); ++i)
        {
            all += (i == 0 ? " " : ", ") + names[i];
        }
        return all + ".";
    }

    void McpController::openNamed(std::size_t index)
    {
        if (pending_ == nullptr)
        {
            return;
        }
        for (const ScriptModule& module : pending_->modules)
        {
            if (module.named && index-- == 0)
            {
                context_->documents->open(newui::utf8ToWide(module.file.path));
                return;
            }
        }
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
        request.modules = importable(request.path);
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
            const std::map<std::string, std::wstring> unsaved = unsavedTexts();
            std::vector<scripting::ScriptFile> modules;
            for (const ScriptModule& module : request.modules)
            {
                const auto found = unsaved.find(pathKey(newui::utf8ToWide(module.file.path)));
                const std::optional<std::wstring> now = found != unsaved.end() ? std::optional<std::wstring>(found->second) : std::nullopt;
                if (now != module.unsaved || !sameOnDisk(module.file))
                {
                    throw HostError(module.file.path + ", which the script can import, changed while the user was being asked: " +
                                    request.path + " was not run");
                }
                modules.push_back(module.file);
            }
            json5::document args;
            json5::from_string(request.argsText, args);
            scriptRun_ = context_->hosts.scripts->startScript(request.path, request.script, scriptArguments(args), modules);
            showStatus("ran " + request.path);
            return mcp::ResultBuilder().num("runId", static_cast<double>(scriptRun_)).finish();
        }
        catch (const std::exception& e)
        {
            return mcp::errorResult(e.what());
        }
    }

    std::size_t McpController::tailStart(const std::string& text, long long maxChars)
    {
        std::size_t from = maxChars > 0 && text.size() > static_cast<std::size_t>(maxChars) ? text.size() - static_cast<std::size_t>(maxChars) : 0;
        while (from < text.size() && (static_cast<unsigned char>(text[from]) & 0xC0u) == 0x80u)
        {
            ++from;   // not inside a UTF-8 character
        }
        return from;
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
            const std::size_t from = tailStart(now.output, maxChars);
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
