// ScriptConsole for a build without Python (CPPTOOLS_SCRIPTING off): it cannot be made, and says why.

#include <scripting/idehosts.h>
#include <scripting/scriptconsole.h>

#include <stdexcept>

namespace scripting
{
    struct ScriptConsole::Impl
    {
    };

    ScriptConsole::ScriptConsole(const std::filesystem::path&)
    {
        throw std::runtime_error("this build has no Python (CPPTOOLS_SCRIPTING is off)");
    }

    ScriptConsole::~ScriptConsole() = default;

    void ScriptConsole::setHost(ScriptConsoleHost*) {}
    ScriptResult ScriptConsole::run(const std::string&, const ScriptContext&) { return {}; }
    bool ScriptConsole::runInBackground(const std::string&, const ScriptContext&) { return false; }
    bool ScriptConsole::handleInBackground(const ScriptEvent&) { return false; }
    bool ScriptConsole::running() const { return false; }
    std::string ScriptConsole::outputSoFar() const { return {}; }
    ScriptProgress ScriptConsole::progress() const { return {}; }
    bool ScriptConsole::abort(std::chrono::milliseconds) { return true; }
    void ScriptConsole::cancel() {}
    void ScriptConsole::setTimeout(std::chrono::seconds) {}
    std::optional<SyntaxProblem> ScriptConsole::checkSyntax(const std::string&) { return std::nullopt; }
    std::string ScriptConsole::version() const { return {}; }

    void setIdeHosts(const IdeHosts&) {}
    bool scriptListensTo(const std::string&) { return false; }
    std::vector<ScriptHandler> scriptHandlers() { return {}; }
    std::size_t removeScriptHandlers(const std::function<bool(const ScriptHandler&)>&) { return 0; }
    unsigned long long scriptHandlersVersion() { return 0; }
    bool scriptCallRunning() { return false; }
}
