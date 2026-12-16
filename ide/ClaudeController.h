#pragma once

#include "IdeContext.h"

#include <claudepanel/sidecar_host.h>
#include <claudepanel/usage.h>

#include <newui/controllers.h>

#include <atomic>
#include <ctime>
#include <filesystem>
#include <memory>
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

        ClaudeController(McpController& mcp, ExplorerController& explorer);
        ~ClaudeController() override;

        // Adds the panel (right dock) and the claude.* commands (none of the sending ones MCP-safe: they spend usage).
        void bind(IdeContext& context);
        // Tests: run this exe (the fake sidecar) with these arguments instead of the bundled Python.
        void setSidecarOverride(std::filesystem::path exe, std::vector<std::string> args);
        // Tests: the account's usage answer is read from this file instead of the network.
        void setAccountReplyOverride(std::filesystem::path file) { accountReplyOverride_ = std::move(file); }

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
        void onEvent(const claudepanel::SidecarEvent& event);   // UI thread
        void onRateLimit(const claudepanel::SidecarEvent& event);
        void showStopped(const std::string& title, const std::string& detail, bool canTryAgain);
        void endTurn();
        void refreshStatus();
        void bindUsagePanel();
        void showUsage();
        void refreshUsage();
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
        IdeContext* context_ = nullptr;
        newui::RunLoop* loop_ = nullptr;
        std::unique_ptr<claudepanel::SidecarHost> host_;
        std::unique_ptr<ClaudePanel> panel_;
        newui::StatusPane* status_ = nullptr;
        claudepanel::UsageTracker usage_;
        newui::TextControl* usageText_ = nullptr;
        newui::Label* usageNote_ = nullptr;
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
