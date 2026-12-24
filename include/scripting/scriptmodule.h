#pragma once

#include <functional>
#include <string>

namespace scripting
{
    // Scripts reach the IDE only through host interfaces: a plain abstract class per area that an ide/ controller implements.
    // The module never includes ide/. How a script's thread reaches the main thread is here; what the IDE can do, which the
    // MCP tools call too, is in idehosts.h.

    // Registers the `codetools` Python module in sys.modules. Needs the interpreter to be running; called once, by
    // ScriptConsole, on the main thread.
    void registerCodetoolsModule();

    // Runs tasks on the main thread. While one is set, every call into a guarded class (scriptmoduleinternal.h, guardClass) from
    // a script's own thread is handed to the main thread, and the script waits for it.
    class ScriptMainThreadHost
    {
    public:
        virtual ~ScriptMainThreadHost() = default;
        // Runs `task` on the main thread, later. Called from any thread; never runs it inside the call.
        virtual void postToMainThread(std::function<void()> task) = 0;
    };
    void setScriptMainThreadHost(ScriptMainThreadHost* host);
    // Clears the host only if it is still `host`.
    void clearScriptMainThreadHost(const ScriptMainThreadHost* host);
    bool hasScriptMainThreadHost();
    // Any thread; false, with the task dropped, when there is no host.
    bool postToScriptMainThread(std::function<void()> task);
    // While set, a script waiting for a call the main thread has not started gives up with codetools.Cancelled (the window is
    // closing).
    void setScriptDispatchAborting(bool aborting);

    // Main thread: whether the IDE is doing something a script asked for right now.
    bool scriptCallRunning();

    // What codetools.progress(fraction, message) last reported; fraction is negative until a script reports one. Any thread.
    struct ScriptProgress
    {
        float fraction = -1.0f;
        std::string message;
    };
    ScriptProgress scriptProgress();
    void resetScriptProgress();
}
