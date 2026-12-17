// The IDE's side of the Claude panel's sidecar (docs/ide-claude-panel-plan.md §2, §4, §5a): starts
// tools/claude_panel/claude_panel.py under the bundled Python in a job object, speaks its line protocol, and keeps
// the billing state itself, so a prompt is refused here as well as in the sidecar.
#pragma once

#include <build/process.h>
#include <mcp/json.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace claudepanel {

// The credential-choosing variables set (non-empty) in env: the same list as claude_panel.py (plan §5a rule 1).
std::vector<std::string> credentialVariables(const build::Environment& env);

// The sidecar's environment, built from scratch: only the system, user-folder and proxy variables it needs (and
// CLAUDE_CONFIG_DIR) are taken from base, plus PYTHONUTF8 / PYTHONDONTWRITEBYTECODE; with apiKey (the panel's own
// setting) it adds ANTHROPIC_API_KEY and the marker that says the IDE chose it.
build::Environment sidecarEnvironment(const build::Environment& base, const std::string& apiKey);

// One message to the sidecar, built field by field; line() is its JSON without the newline.
class Message {
public:
    explicit Message(std::string_view type);
    Message& str(std::string_view key, std::string_view value);
    Message& num(std::string_view key, double value);
    Message& boolean(std::string_view key, bool value);
    std::string line() const;
    const std::string& type() const { return type_; }

private:
    std::string type_;
    std::string body_;
};

// s as a JSON string literal (UTF-8 sanitized).
std::string jsonQuote(std::string_view s);

struct SidecarConfig {
    std::filesystem::path python;    // the bundled python.exe; empty: run `script` itself (a test's fake sidecar)
    std::filesystem::path script;    // claude_panel.py
    std::vector<std::string> args;   // after the script
    std::filesystem::path cwd;
    std::string apiKey;              // empty: the user's Claude Code login
    std::chrono::milliseconds readyTimeout{30000};
    std::chrono::milliseconds shutdownGrace{3000};
};

// A message from the sidecar (type is its "type"), or one of the host's own, all "host.*":
//   host.sent (line = what was written), host.stderr, host.protocolError, host.readyTimeout,
//   host.exited (message: code, expected, stderr = the last lines).
struct SidecarEvent {
    std::string type;
    std::string line;
    std::shared_ptr<const mcp::JsonReply> message;   // the parsed line; null for host.sent / host.stderr
};

enum class Refusal { None, NotRunning, NotReady, TurnRunning, LimitReached, PaidUsageDetected, WriteFailed, NotThroughSend };
const char* refusalText(Refusal refusal);

class SidecarHost {
public:
    using EventHandler = std::function<void(const SidecarEvent&)>;   // any thread; must not block

    static constexpr std::size_t kMaxLineBytes = 16u << 20;   // as the MCP pipe
    static constexpr int kCrashLoopExits = 3;
    static constexpr std::chrono::seconds kCrashLoopWindow{60};
    static constexpr std::size_t kStderrKept = 20;
    // The sidecar's environment (plan §5a rule 1). The credential names are kept equal to claude_panel.py's
    // CREDENTIAL_VARIABLES / CREDENTIAL_PREFIXES / API_KEY_MARKER.
    static constexpr std::array<std::string_view, 5> kCredentialVariables = {
        "ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN", "CLAUDE_CODE_OAUTH_TOKEN", "ANTHROPIC_BASE_URL",
        "GOOGLE_APPLICATION_CREDENTIALS"};
    static constexpr std::array<std::string_view, 6> kCredentialPrefixes = {
        "CLAUDE_CODE_USE_", "AWS_", "ANTHROPIC_VERTEX_", "ANTHROPIC_AWS_", "ANTHROPIC_BEDROCK_", "ANTHROPIC_FOUNDRY_"};
    static constexpr std::string_view kApiKeyMarker = "CODETOOLS_PANEL_API_KEY_CHOSEN";
    // The only variables the sidecar inherits; everything else, credentials included, is left out.
    static constexpr std::array<std::string_view, 18> kInheritedVariables = {
        "SystemRoot", "windir", "PATH", "TEMP", "TMP", "USERPROFILE", "APPDATA", "LOCALAPPDATA", "HOMEDRIVE", "HOMEPATH",
        "ComSpec", "PATHEXT", "NUMBER_OF_PROCESSORS", "PROCESSOR_ARCHITECTURE", "HTTP_PROXY", "HTTPS_PROXY", "NO_PROXY",
        "CLAUDE_CONFIG_DIR"};

    explicit SidecarHost(EventHandler handler);
    ~SidecarHost();
    SidecarHost(const SidecarHost&) = delete;
    SidecarHost& operator=(const SidecarHost&) = delete;

    // False, with `error`, when it is running already, a path is missing, the crash-loop guard holds, or the
    // process cannot start. "ready" (or host.readyTimeout / host.exited) follows as an event.
    bool start(const SidecarConfig& config, std::string& error);
    // Sends "shutdown", waits up to the grace period, then kills the tree.
    void shutdown();

    // A prompt, refused here (nothing is written) while not ready, during a turn, or after a limit or paid usage.
    Refusal prompt(const std::string& conversationId, const std::string& text);
    // Any other message (start, interrupt, approval, contextRequest). Refused only when not running.
    Refusal send(const Message& message);
    // The user's "Try again" after a limit's reset: clears the limit here and in the sidecar. Never clears paid usage.
    Refusal clearLimit();

    // The folder open in the IDE (UTF-8; empty: none). The sidecar's checkPath requests are answered against it, here,
    // on the reader thread: each path's paths::CheckedPath kind and whether it leads under this folder.
    void setOpenFolder(const std::string& folder);
    static constexpr std::size_t kMaxCheckedPaths = 64;

    bool running() const;
    bool ready() const;
    // Process `pid` is the sidecar or one it started (the engine, the engine's codetools_mcp bridge).
    bool owns(unsigned long pid) const { return process_.contains(pid); }
    bool turnRunning() const;
    bool limitReached() const;
    // Once set, stays set for this host's life (restarting the sidecar does not clear it).
    bool paidUsageDetected() const;
    // False after kCrashLoopExits unexpected exits within kCrashLoopWindow, until allowRestart().
    bool restartAllowed() const;
    void allowRestart();
    int protocolErrors() const;

private:
    void onLine(const std::string& line);
    void onErrorLine(const std::string& line);
    void onExit(int code);
    void emit(const SidecarEvent& event);
    void hostEvent(const std::string& type, const std::string& jsonFields);
    void answerCheckPath(const mcp::JsonReply& request);
    Refusal write(const std::string& line);
    void watchReady(std::chrono::milliseconds timeout, unsigned generation);
    bool restartAllowedLocked() const;

    EventHandler handler_;
    build::Process process_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    bool running_ = false;
    bool ready_ = false;
    bool turn_ = false;
    bool limit_ = false;
    bool paid_ = false;
    bool stopping_ = false;
    unsigned generation_ = 0;
    int protocolErrors_ = 0;
    std::chrono::milliseconds grace_{3000};
    std::string openFolder_;
    std::deque<std::string> stderr_;
    std::deque<std::chrono::steady_clock::time_point> crashes_;
    std::thread watchdog_;
};

} // namespace claudepanel
