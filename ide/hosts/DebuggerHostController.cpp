#include "DebuggerHostController.h"

#include "../DebuggerController.h"
#include "../RunController.h"

#include <mcp/json.h>

#include <filesystem>
#include <string_view>

using scripting::HostError;

namespace codetools
{
    DebuggerHostController::DebuggerHostController(DebuggerController& debugger, RunController& run)
        : debugger_(debugger), run_(run), service_(debugger.session(), mcp::PolicyLevel::Full)
    {
    }

    void DebuggerHostController::startDebugging(const scripting::DebugStart& start)
    {
        std::string error;
        byF5_ = start.exe.empty();
        if (byF5_)
        {
            if (!start.arguments.empty() || !start.folder.empty())
            {
                throw HostError("args and cwd go with exe: a target's are in its launch settings");
            }
            if (!run_.startDebugging(error))
            {
                throw HostError(error);
            }
            return;
        }
        if (run_.starting())
        {
            throw HostError("a program is being built to start already");
        }
        dbg::LaunchOptions options;
        options.exe = std::filesystem::u8path(start.exe);
        options.args = start.arguments;
        options.cwd = std::filesystem::u8path(start.folder);
        if (!options.exe.is_absolute() || (!options.cwd.empty() && !options.cwd.is_absolute()))
        {
            throw HostError("exe and cwd must be absolute paths");
        }
        if (const dbg::Result launched = debugger_.launch(options); !launched.ok)
        {
            throw HostError(launched.error);
        }
    }

    std::string DebuggerHostController::debugStartError()
    {
        return !byF5_ || run_.starting() || debugger_.active() ? std::string() : run_.notStarted();
    }

    std::string DebuggerHostController::debugCommand(const std::string& name, const std::string& arguments)
    {
        if (name == "debug_stop" && run_.starting())
        {
            run_.stop();
        }
        mcp::JsonReply asked;
        json5::from_string(arguments, asked.doc());
        mcp::ResultBuilder with;
        if (asked.doc().is_object())
        {
            for (auto [key, value] : json5::object_view(asked.doc()))
            {
                with.value(key, value);
            }
        }
        with.num("timeoutMs", 0);   // the main thread doesn't wait
        const mcp::JsonReply args = with.finish();
        const mcp::JsonReply reply = service_.call(name, args.doc());
        const json5::value state = mcp::jget(reply.doc(), "state");
        if (!state.is_string())
        {
            if (!mcp::jget(reply.doc(), "ok").get_bool(false))
            {
                throw HostError(mcp::jget(reply.doc(), "error").get_c_str("the debugger did not answer"));
            }
            return mcp::toJsonText(reply);
        }
        // The loader's first stop is on the way, and so is a build before the program.
        const bool passing = debugger_.launching() && std::string_view(state.get_c_str("")) == "paused" &&
                             std::string_view(mcp::jget(mcp::jget(reply.doc(), "stop"), "kind").get_c_str("")) == "initialBreak";
        mcp::ResultBuilder b;
        for (auto [key, value] : json5::object_view(reply.doc()))
        {
            if (std::string_view(key) == "state" && (passing || run_.starting()))
            {
                b.str("state", "launching");
            }
            else if (std::string_view(key) != "ok" && std::string_view(key) != "timedOut")
            {
                b.value(key, value);
            }
        }
        return mcp::toJsonText(b.finish());
    }
}
