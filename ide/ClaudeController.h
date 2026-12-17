#pragma once

#include "IdeContext.h"

#include <claudepanel/approvals.h>
#include <claudepanel/sidecar_host.h>
#include <claudepanel/tool_log.h>
#include <claudepanel/context.h>
#include <claudepanel/message_log.h>
#include <claudepanel/usage.h>

#include <newui/controllers.h>

#include <functional>

#include <atomic>
#include <ctime>
#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace newui
{
    class RunLoop;
    class StatusPane;
    class Label;
    class TextControl;
}

namespace codetools
{
    class BuildController;
    class ClaudeLogView;
    class ClaudePanel;
    class ExplorerController;
    class McpController;

    // The Claude panel's controller (docs/ide-claude-panel-plan.md): runs the sidecar, drives the panel (ClaudePanel) and
    // the status-bar item. Billing state (§5a) is shown loudly and never cleared by anything automatic.
    class ClaudeController : public newui::Controller
    {
    public:
        static constexpr int kUsageTickSeconds = 30;
        // Account reads (claudepanel::fetchAccountUsage): at most this often when polled (Usage panel open or a turn
        // running) or after a turn; the button always reads. After a failure the wait doubles up to kAccountMaxBackoff.
        static constexpr int kAccountPollSeconds = 60;
        static constexpr int kAccountAfterTurnSeconds = 15;
        static constexpr int kAccountMaxBackoffSeconds = 600;

        ClaudeController(McpController& mcp, ExplorerController& explorer, BuildController& build);
        ~ClaudeController() override;

        // Adds the panel (right dock) and the claude.* commands (none of the sending ones MCP-safe: they spend usage).
        void bind(IdeContext& context);
        // Tests: run this exe (the fake sidecar) with these arguments instead of the bundled Python.
        void setSidecarOverride(std::filesystem::path exe, std::vector<std::string> args);
        // Tests: the account's usage answer is read from this file instead of the network.
        void setAccountReplyOverride(std::filesystem::path file) { accountReplyOverride_ = std::move(file); }
        // The groups the cards' Always allow has allowed for the open folder ("build, debug"), on top of the user's own
        // setting for every folder (claude.alwaysAllow). Kept outside the folder (Workspace.h, private).
        void setFolderAlwaysAllowed(const std::string& groups);
        // The folder's groups changed: keeps them and returns the file they are in, empty when that failed.
        std::function<std::string(const std::string& groups)> onAlwaysAllowedChanged;
        // Where the tool log goes (one file a day); empty: no log.
        void setToolLogFolder(const std::filesystem::path& folder);
        const claudepanel::ToolLog* toolLog() const { return toolLog_.get(); }

        // Sends a prompt, starting the sidecar and a conversation first when needed. False (with the reason shown)
        // when refused.
        bool ask(const std::string& prompt);
        void stop();
        void newConversation();

        const claudepanel::SidecarHost& host() const { return *host_; }

    protected:
        void beforeDestruction() override;

    private:
        bool ensureStarted();
        void startConversation();
        void tryAgain();
        // The Problems list's selected problem, or the build's errors, as a prompt with the lines around each.
        void fixProblem();
        void fixBuildErrors();
        void askToFix(const std::string& prompt);
        // A file's text now, unsaved edits included, for a prompt. Only local files under the open folder: the rule for
        // what Claude reads unasked (plan §5b).
        std::optional<std::string> sourceText(const std::filesystem::path& file) const;
        void onEvent(const claudepanel::SidecarEvent& event);   // UI thread
        void onRateLimit(const claudepanel::SidecarEvent& event);
        void showStopped(const std::string& title, const std::string& detail, bool canTryAgain);
        void endTurn();
        void refreshStatus();
        void bindUsagePanel();
        void showUsage();
        void refreshUsage();
        void refreshContext();
        void bindLogPanel();
        // The panel's clicks: a tool row's file (local files only, relative to the open folder) and a link (http/s).
        void openFile(const std::string& path, int line);
        void openUrl(const std::string& url);
        // Approvals (plan §5). policy: what decided it, for the log ("rule", "user: allow once", ...).
        void onApprove(const claudepanel::SidecarEvent& e);
        void answerApproval(const std::string& requestId, claudepanel::Approvals::Answer answer);
        void sendApproval(const std::string& requestId, const char* decision, const std::string& policy, const std::string& message = {});
        void showNextApproval();
        void denyWaiting(const std::string& why);   // the sidecar still waits on each
        // Coalesced: one refresh per burst of entries (streaming sends many).
        void scheduleLogRefresh();
        void requestContext();   // the Context tab's Refresh
        void tickUsage();   // every kUsageTickSeconds, so the reset countdowns stay current
        // userAsked: the button (ignores the waits). minGapSeconds: since the last read.
        void refreshAccount(bool userAsked, int minGapSeconds);
        void onAccountUsage(const claudepanel::AccountFetch& result);
        void joinAccountThread();
        void say(const std::string& line);
        void sayRefusal(claudepanel::Refusal refusal);
        claudepanel::SidecarConfig config() const;

        McpController& mcp_;
        ExplorerController& explorer_;
        BuildController& build_;
        IdeContext* context_ = nullptr;
        newui::RunLoop* loop_ = nullptr;
        std::unique_ptr<claudepanel::SidecarHost> host_;
        std::unique_ptr<ClaudePanel> panel_;
        newui::StatusPane* status_ = nullptr;
        claudepanel::UsageTracker usage_;
        newui::TextControl* usageText_ = nullptr;
        newui::Label* usageNote_ = nullptr;
        claudepanel::ContextTracker contextView_;
        claudepanel::MessageLog log_;
        claudepanel::Approvals approvals_;
        bool ideAsking_ = false;
        std::string folderAllowed_;
        static constexpr int kMinTurns = 1;
        static constexpr int kMaxTurns = 500;
        static constexpr const char* kContinuePrompt = "Continue where you stopped.";
        static int maxTurns();   // claude.maxTurns, clamped
        void applyAlwaysAllowed();   // the setting's groups and the folder's
        bool saveAlwaysAllowed(const std::string& group);   // false: not kept (said in Output)
        // A tool call between its start and its result: the row's time and the tool log's record.
        struct RunningTool
        {
            std::string tool;
            std::string argsJson;
            std::chrono::steady_clock::time_point started;
            std::string policy = "allowed without asking (read-only)";
            bool denied = false;
        };
        std::map<std::string, RunningTool> running_;   // by toolUseId
        std::unique_ptr<claudepanel::ToolLog> toolLog_;

        // A file Claude's tools changed in a turn: its exact text (line ends too) before the first change and after the last.
        struct TurnEdit
        {
            std::wstring path;
            std::wstring before;
            std::wstring after;
        };
        std::vector<TurnEdit> turnEdits_;   // the turn running now
        std::vector<TurnEdit> undoable_;    // the last finished turn's, until the next turn starts
        void noteEdit(const std::wstring& path, const std::wstring& before, const std::wstring& after);
        void showTurnChanges();
        void undoTurn();
        // The newest running call of `tool` was allowed or denied, and why.
        void decided(const std::string& tool, const std::string& policy, bool denied);
        void logTool(const RunningTool& call, const std::string& outcome, double seconds);   // the IDE's question bar is asking about one of the panel's calls
        std::unique_ptr<ClaudeLogView> logView_;
        bool logRefreshPosted_ = false;
        newui::TextControl* contextText_ = nullptr;
        std::filesystem::path accountReplyOverride_;
        std::thread accountThread_;
        std::atomic<bool> accountBusy_{false};
        std::time_t accountLastTry_ = 0;
        std::time_t accountNextAllowed_ = 0;   // after a failure
        int accountFailures_ = 0;
        std::filesystem::path overrideExe_;
        std::vector<std::string> overrideArgs_;
        std::string conversationId_;
        bool conversationStarted_ = false;
        std::string pendingPrompt_;
        bool working_ = false;
        std::string tool_;         // the tool running now, for the status bar
        std::string account_;      // "subscription" or "API key", once the engine said
        std::string limitUse_;     // "5-hour limit 62%"
        std::string resetsAt_;     // "15:40", while limit-stopped
    };
}
