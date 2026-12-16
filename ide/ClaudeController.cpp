#include "ClaudeController.h"

#include "ClaudePanel.h"
#include "CommandsController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "McpController.h"
#include "OutputController.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <random>

namespace codetools
{
    namespace
    {
        std::filesystem::path exeDir()
        {
            wchar_t buffer[MAX_PATH * 4] = {};
            ::GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
            return std::filesystem::path(buffer).parent_path();
        }

        std::string newConversationId()
        {
            std::random_device rd;
            std::mt19937_64 gen((static_cast<std::uint64_t>(rd()) << 32) ^ rd());
            char buffer[40];
            std::snprintf(buffer, sizeof(buffer), "%016llx%016llx", static_cast<unsigned long long>(gen()),
                          static_cast<unsigned long long>(gen()));
            return buffer;
        }

        json5::value value(const claudepanel::SidecarEvent& e, const char* key)
        {
            return e.message ? mcp::jget(e.message->doc(), key) : json5::value();
        }

        std::string field(const claudepanel::SidecarEvent& e, const char* key)
        {
            const json5::value v = value(e, key);
            return v.is_string() ? v.get_c_str() : std::string();
        }

        // resetsAt as local time: "2026-12-15 15:40 (in 2 h 10 min)", or just "15:40" when shortForm.
        std::string resetText(const claudepanel::SidecarEvent& e, bool shortForm)
        {
            const json5::value at = value(e, "resetsAt");
            if (!at.is_number())
            {
                return "unknown";
            }
            const std::time_t t = static_cast<std::time_t>(at.get<double>());
            std::tm local{};
            localtime_s(&local, &t);
            char buffer[64];
            std::strftime(buffer, sizeof(buffer), shortForm ? "%H:%M" : "%Y-%m-%d %H:%M", &local);
            std::string when = buffer;
            const auto minutes = (t - std::time(nullptr)) / 60;
            if (!shortForm && minutes > 0)
            {
                when += " (in " + std::to_string(minutes / 60) + " h " + std::to_string(minutes % 60) + " min)";
            }
            return when;
        }

        std::string clockTime(std::time_t t)
        {
            std::tm local{};
            localtime_s(&local, &t);
            char buffer[16];
            std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &local);
            return buffer;
        }

        newui::SubView* loadPanelBody(const char* name)
        {
            newui::View* loaded = newui::Bundle::instance().loadView(name);
            auto* sub = dynamic_cast<newui::SubView*>(loaded);
            if (sub == nullptr && loaded != nullptr)
            {
                loaded->destroy();
                delete loaded;
            }
            if (sub != nullptr)
            {
                sub->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
            }
            return sub;
        }
    }

    ClaudeController::ClaudeController(McpController& mcp, ExplorerController& explorer)
        : mcp_(mcp), explorer_(explorer)
    {
        host_ = std::make_unique<claudepanel::SidecarHost>([this](const claudepanel::SidecarEvent& e) {
            if (loop_ != nullptr)
            {
                loop_->post(this, [this, e]() { onEvent(e); });
            }
        });
    }

    ClaudeController::~ClaudeController() = default;

    void ClaudeController::bind(IdeContext& context)
    {
        context_ = &context;
        loop_ = &newui::RunLoop::current();

        auto* panel = new newui::Panel("claude", "Claude", newui::PanelBody::Fill);
        if (newui::SubView* body = loadPanelBody("claudepanel"))
        {
            panel->body().addChild(body);
            panel_ = std::make_unique<ClaudePanel>(*body);
            panel_->onSend = [this](const std::string& text) { ask(text); };
            panel_->onStop = [this]() { stop(); };
            panel_->onNewConversation = [this]() { newConversation(); };
            panel_->onTryAgain = [this]() { tryAgain(); };
            panel_->onShowUsage = [this]() { showUsage(); };
        }
        newui::PanelSpec spec;
        spec.id = "claude";
        spec.title = "Claude";
        spec.side = newui::DockSide::Right;
        spec.panel = panel;
        context.docks->add(spec);
        bindUsagePanel();
        status_ = context.frame->rootView().findView<newui::StatusPane>("statusClaude");
        if (status_ != nullptr)
        {
            status_->onMouseDown.add([this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
                showUsage();
                return newui::SyncReturn::Handled;
            });
        }

        CommandsController& commands = *context.commands;
        commands.add(mcpSafe({"view.claude", [this]() { context_->docks->showPanel("claude"); }}));
        commands.add(mcpSafe({"view.claudeUsage", [this]() { showUsage(); }}));
        // The rest are not MCP-safe: they spend the user's Claude usage, or end what Claude is doing.
        commands.add({"claude.ask", [this]() {
            context_->docks->showPanel("claude");
            if (panel_)
            {
                panel_->focusInput();
            }
        }});
        commands.add({"claude.askAboutActiveDocument", [this]() {
            const std::wstring path = context_->documents->tabs().activePath();
            if (path.empty())
            {
                say("Claude: open a document first.");
                return;
            }
            context_->docks->showPanel("claude");
            ask("In two or three sentences, say what " + newui::wideToUtf8(path) +
                " is for. Read it with the codetools read_document tool; change nothing.");
        }});
        commands.add({"claude.stop", [this]() { stop(); }});
        commands.add({"claude.newConversation", [this]() { newConversation(); }});
    }

    void ClaudeController::setSidecarOverride(std::filesystem::path exe, std::vector<std::string> args)
    {
        overrideExe_ = std::move(exe);
        overrideArgs_ = std::move(args);
    }

    claudepanel::SidecarConfig ClaudeController::config() const
    {
        claudepanel::SidecarConfig config;
        if (!overrideExe_.empty())
        {
            config.script = overrideExe_;
            config.args = overrideArgs_;
        }
        else
        {
            const std::filesystem::path dir = exeDir() / "claude";
            config.python = dir / "python" / "python.exe";
            config.script = dir / "claude_panel.py";
        }
        config.cwd = std::filesystem::u8path(explorer_.folder());
        return config;   // apiKey empty: the user's Claude Code login (plan §5a)
    }

    bool ClaudeController::ensureStarted()
    {
        if (host_->running())
        {
            return true;
        }
        if (mcp_.pipeName().empty())
        {
            say("Claude: the IDE is not serving its tools (MCP is off), so Claude cannot start.");
            if (panel_)
            {
                panel_->appendNote("Claude cannot start: the IDE is not serving its tools (MCP is off).");
            }
            return false;
        }
        std::string error;
        if (!host_->start(config(), error))
        {
            say("Claude: " + error);
            if (panel_)
            {
                panel_->appendNote("Claude cannot start: " + error);
            }
            return false;
        }
        conversationStarted_ = false;
        say("Claude: starting...");
        return true;
    }

    void ClaudeController::startConversation()
    {
        conversationId_ = newConversationId();
        conversationStarted_ = false;
        host_->setOpenFolder(explorer_.folder());   // Read/Grep/Glob paths are checked against it
        const std::filesystem::path bridge = exeDir() / "codetools_mcp.exe";
        host_->send(claudepanel::Message("start")
                        .str("conversationId", conversationId_)
                        .str("bridge", bridge.u8string())
                        .str("pipe", newui::wideToUtf8(mcp_.pipeName()))
                        .str("cwd", explorer_.folder()));
    }

    bool ClaudeController::ask(const std::string& prompt)
    {
        // The billing state first: it is the reason to refuse, even when nothing is running.
        claudepanel::Refusal refusal = claudepanel::Refusal::None;
        if (host_->paidUsageDetected())
        {
            refusal = claudepanel::Refusal::PaidUsageDetected;
        }
        else if (host_->limitReached())
        {
            refusal = claudepanel::Refusal::LimitReached;
        }
        else if (host_->turnRunning() || !pendingPrompt_.empty() || working_)
        {
            refusal = claudepanel::Refusal::TurnRunning;
        }
        if (refusal != claudepanel::Refusal::None)
        {
            sayRefusal(refusal);
            return false;
        }
        if (!ensureStarted())
        {
            return false;
        }
        say("You: " + prompt);
        if (panel_)
        {
            panel_->appendUser(prompt);
        }
        working_ = true;
        tool_.clear();
        if (panel_)
        {
            panel_->setBusy(true);
        }
        refreshStatus();
        if (!host_->ready() || !conversationStarted_)
        {
            pendingPrompt_ = prompt;   // sent on "started"
            return true;
        }
        host_->setOpenFolder(explorer_.folder());
        const claudepanel::Refusal r = host_->prompt(conversationId_, prompt);
        if (r != claudepanel::Refusal::None)
        {
            sayRefusal(r);
            endTurn();
            return false;
        }
        return true;
    }

    void ClaudeController::stop()
    {
        if (host_->turnRunning())
        {
            host_->send(claudepanel::Message("interrupt").str("conversationId", conversationId_));
        }
        if (!pendingPrompt_.empty())
        {
            pendingPrompt_.clear();
            endTurn();
        }
    }

    void ClaudeController::newConversation()
    {
        if (working_)
        {
            sayRefusal(claudepanel::Refusal::TurnRunning);
            return;
        }
        if (panel_)
        {
            panel_->clearConversation();
        }
        if (host_->ready())
        {
            startConversation();
        }
    }

    void ClaudeController::tryAgain()
    {
        const claudepanel::Refusal r = host_->clearLimit();
        if (r != claudepanel::Refusal::None)
        {
            sayRefusal(r);
            return;
        }
        resetsAt_.clear();
        say("Claude: limit cleared by the user; the next prompt will be sent.");
        if (panel_)
        {
            panel_->setScheme(ClaudePanel::Scheme::Normal);
            panel_->appendNote("You cleared the limit. The next prompt is sent; if the limit still holds it stops again.");
        }
        refreshStatus();
    }

    void ClaudeController::showStopped(const std::string& title, const std::string& detail, bool canTryAgain)
    {
        say("==================== " + title + " ====================");
        say(detail);
        if (panel_)
        {
            panel_->setScheme(ClaudePanel::Scheme::Stopped, title, detail, canTryAgain);
        }
        endTurn();
    }

    void ClaudeController::endTurn()
    {
        working_ = false;
        tool_.clear();
        pendingPrompt_.clear();
        if (panel_)
        {
            panel_->endReply();
            panel_->setBusy(false);
        }
        refreshStatus();
    }

    void ClaudeController::onRateLimit(const claudepanel::SidecarEvent& e)
    {
        const std::string window = claudepanel::UsageTracker::windowName(field(e, "window"));
        const json5::value used = value(e, "utilization");
        if (used.is_number() && field(e, "window") != "overage")
        {
            limitUse_ = window + " limit " + std::to_string(static_cast<int>(used.get<double>() * 100.0 + 0.5)) + "%";
        }
        if (field(e, "status") == "allowed_warning" && panel_)
        {
            panel_->setWarning("Claude: " + (limitUse_.empty() ? "nearing the " + window + " limit" : limitUse_ + " used") + ".");
        }
        const std::string overage = field(e, "overageStatus");
        if (overage == "allowed" || overage == "allowed_warning")
        {
            say("Claude: WARNING - your account reports pay-as-you-go is ON. This IDE still stops at a limit; "
                "check Settings > Usage on claude.ai.");
            if (panel_)
            {
                panel_->setOverage("Your account reports pay-as-you-go is ON: a limit would not stop Claude Code outside "
                                   "this panel. This panel still stops.");
            }
        }
        refreshStatus();
    }

    void ClaudeController::bindUsagePanel()
    {
        auto* panel = new newui::Panel("claudeUsage", "Claude Usage", newui::PanelBody::Fill);
        if (newui::SubView* body = loadPanelBody("claudeusage"))
        {
            panel->body().addChild(body);
            usageText_ = body->findView<newui::TextControl>("claudeUsageText");
            usageNote_ = body->findView<newui::Label>("claudeUsageNote");
            if (auto* refresh = body->findView<newui::Button>("claudeUsageRefreshButton"))
            {
                refresh->onClick.add([this](newui::Control&) {
                    refreshAccount(true, 0);
                    return newui::SyncReturn::Handled;
                });
            }
            if (auto* scroll = body->findView<newui::ScrollView>("claudeUsageScroll"))
            {
                scroll->vBar()->useFluentStyle(true);
                scroll->hBar()->useFluentStyle(true);
            }
        }
        newui::PanelSpec spec;
        spec.id = "claudeUsage";
        spec.title = "Claude Usage";
        spec.side = newui::DockSide::Right;
        spec.panel = panel;
        context_->docks->add(spec);
        refreshUsage();
        tickUsage();
    }

    void ClaudeController::showUsage()
    {
        refreshUsage();
        context_->docks->showPanel("claudeUsage");
        refreshAccount(false, kAccountAfterTurnSeconds);
    }

    void ClaudeController::joinAccountThread()
    {
        if (accountThread_.joinable())
        {
            accountThread_.join();
        }
    }

    void ClaudeController::refreshAccount(bool userAsked, int minGapSeconds)
    {
        const std::time_t now = std::time(nullptr);
        if (accountBusy_)
        {
            return;
        }
        if (!userAsked && (now < accountNextAllowed_ || now - accountLastTry_ < minGapSeconds))
        {
            return;
        }
        joinAccountThread();   // the last one has finished: accountBusy_ is false
        accountBusy_ = true;
        accountLastTry_ = now;
        if (usageNote_ != nullptr)
        {
            usageNote_->setText("Reading your account...");
        }
        const std::filesystem::path replyFile = accountReplyOverride_;
        accountThread_ = std::thread([this, replyFile]() {
            claudepanel::AccountFetch result =
                replyFile.empty() ? claudepanel::fetchAccountUsage() : claudepanel::accountUsageFromFile(replyFile);
            loop_->post(this, [this, result]() { onAccountUsage(result); });
        });
    }

    void ClaudeController::onAccountUsage(const claudepanel::AccountFetch& result)
    {
        accountBusy_ = false;
        const std::time_t now = std::time(nullptr);
        std::string note;
        if (result.ok)
        {
            accountFailures_ = 0;
            accountNextAllowed_ = 0;
            usage_.setAccountUsage(result.usage, now);
            const std::string session = usage_.sessionUse();
            if (!session.empty())
            {
                limitUse_ = session;
            }
            if (panel_ && result.usage.creditsKnown && result.usage.creditsEnabled)
            {
                panel_->setOverage("Your account has usage credits (pay-as-you-go) ON: use past the plan limits can be "
                                   "billed. This panel still stops at a limit. Turn them off on claude.ai, Settings > Usage.");
            }
            note = "Your account, read at " + clockTime(now) + ". Refreshes each minute while open.";
        }
        else
        {
            // Every failure waits before the next automatic try, doubling: never a tight retry loop on the account.
            accountFailures_ = std::min(accountFailures_ + 1, 8);
            accountNextAllowed_ = now + std::min<std::time_t>(kAccountMaxBackoffSeconds,
                                                              static_cast<std::time_t>(kAccountPollSeconds) << (accountFailures_ - 1));
            usage_.setAccountError(result.error, now);
            note = "Could not read your account; see below.";
        }
        if (usageNote_ != nullptr)
        {
            usageNote_->setText(note);
        }
        refreshUsage();
        refreshStatus();
    }

    void ClaudeController::refreshUsage()
    {
        if (usageText_ == nullptr)
        {
            return;
        }
        // Read-only vetoes model edits too: lifted for the replace.
        usageText_->inputTraits().setReadOnly(false);
        usageText_->model().clear();
        usageText_->model().insert(0, newui::utf8ToWide(usage_.report(std::time(nullptr))));
        usageText_->inputTraits().setReadOnly(true);
    }

    void ClaudeController::tickUsage()
    {
        // Timers need the loop running: started from a posted task.
        loop_->post(this, [this]() {
            loop_->postDelayed(this, std::chrono::milliseconds(kUsageTickSeconds * 1000), [this]() {
                refreshUsage();
                if (working_ || context_->docks->panelShown("claudeUsage"))
                {
                    refreshAccount(false, kAccountPollSeconds);
                }
                return false;   // repeats
            });
        });
    }

    void ClaudeController::onEvent(const claudepanel::SidecarEvent& e)
    {
        const std::string& type = e.type;
        usage_.onEvent(e, std::time(nullptr));
        if (type == "rateLimit" || type == "limitReached" || type == "account" || type == "started" ||
            type == "turnEnd")
        {
            refreshUsage();
        }
        if (type == "ready")
        {
            startConversation();
        }
        else if (type == "started")
        {
            conversationStarted_ = true;
            if (!pendingPrompt_.empty())
            {
                const std::string prompt = std::move(pendingPrompt_);
                pendingPrompt_.clear();
                host_->setOpenFolder(explorer_.folder());
        const claudepanel::Refusal r = host_->prompt(conversationId_, prompt);
                if (r != claudepanel::Refusal::None)
                {
                    sayRefusal(r);
                    endTurn();
                }
            }
        }
        else if (type == "delta")
        {
            if (panel_)
            {
                panel_->appendAssistant(field(e, "text"));
            }
        }
        else if (type == "tool")
        {
            if (!field(e, "name").empty())
            {
                tool_ = field(e, "name");
                say("Claude: [tool] " + tool_);
                if (panel_)
                {
                    panel_->appendNote(tool_);
                }
                refreshStatus();
            }
        }
        else if (type == "approve")
        {
            // No approval cards yet (C-3): anything not pre-approved as read-only is denied.
            const std::string what = field(e, "summary").empty() ? field(e, "tool") : field(e, "summary");
            say("Claude: [denied] " + what + " (approvals come later)");
            if (panel_)
            {
                panel_->appendNote("denied " + what + ": this IDE build cannot ask you yet, so it says no");
            }
            host_->send(claudepanel::Message("approval")
                            .str("requestId", field(e, "requestId"))
                            .str("decision", "deny")
                            .str("message", "This IDE build cannot approve tool use yet; only reading is allowed."));
        }
        else if (type == "pathDenied")
        {
            // Not local (a share, network drive, device or URL): refused without asking (plan §5b).
            say("Claude: [denied] " + field(e, "tool") + ": " + field(e, "text"));
            if (panel_)
            {
                panel_->appendNote("denied " + field(e, "tool") + ": " + field(e, "text"));
            }
        }
        else if (type == "account")
        {
            account_ = field(e, "auth") == "apiKey" ? "API key" : "subscription";
            say(std::string("Claude: using ") + (account_ == "API key" ? "an API key (billed to that API account)"
                                                                         : "your Claude Code login (subscription)"));
            if (panel_)
            {
                panel_->setAccount(account_ == "API key" ? "Using an API key (billed to that API account)"
                                                         : "Using your Claude Code login (subscription)");
            }
            refreshStatus();
        }
        else if (type == "rateLimit")
        {
            onRateLimit(e);
        }
        else if (type == "limitReached")
        {
            resetsAt_ = resetText(e, true);
            const std::string window = claudepanel::UsageTracker::windowName(field(e, "window"));
            showStopped("Claude usage limit reached. Nothing more is being sent.",
                        "Limit: " + window + ". Resets: " + resetText(e, false) +
                            ".\nThis panel never continues on paid usage.",
                        true);
        }
        else if (type == "paidOfferRefused")
        {
            showStopped("Claude usage limit reached: paid usage refused.",
                        "The engine offered to continue on paid usage. This panel refused; nothing more is sent.\n"
                        "This panel never continues on paid usage.",
                        true);
        }
        else if (type == "paidUsageDetected")
        {
            showStopped("STOPPED: the engine reported pay-as-you-go usage.",
                        "The Claude Usage panel (Usage button) shows what was reported. Usage credits can only be\n"
                        "turned off on your account: claude.ai, Settings > Usage.\n"
                        "Claude stays stopped until the IDE restarts.",
                        false);
        }
        else if (type == "turnEnd")
        {
            refreshAccount(false, kAccountAfterTurnSeconds);
            const json5::value usage = value(e, "usage");
            say("Claude: turn done (input " + std::to_string(static_cast<long long>(mcp::jget(usage, "input_tokens").get<double>())) +
                ", output " + std::to_string(static_cast<long long>(mcp::jget(usage, "output_tokens").get<double>())) + " tokens)");
        }
        else if (type == "turnFinished")
        {
            const std::string reason = field(e, "stopReason");
            if (reason == "user" && panel_)
            {
                panel_->appendNote("stopped");
            }
            endTurn();
        }
        else if (type == "error" || type == "refused")
        {
            const std::string text = std::string(type == "error" ? "ERROR " : "refused ") + "(" + field(e, "kind") +
                                     field(e, "reason") + "): " + field(e, "text");
            say("Claude: " + text);
            if (panel_)
            {
                panel_->appendNote(text);
            }
            if (!host_->turnRunning())
            {
                endTurn();
            }
        }
        else if (type == "host.exited")
        {
            const bool expected = e.message && mcp::jget(e.message->doc(), "expected").get_bool();
            conversationStarted_ = false;
            if (!expected)
            {
                say("Claude stopped unexpectedly. " + e.line);
                if (panel_)
                {
                    panel_->appendNote("Claude stopped unexpectedly. " + e.line);
                }
            }
            endTurn();
        }
        else if (type == "host.readyTimeout" || type == "host.protocolError")
        {
            say("Claude: " + e.line);
        }
        else if (type == "host.stderr")
        {
            say("Claude (stderr): " + e.line);
        }
    }

    void ClaudeController::refreshStatus()
    {
        if (status_ == nullptr)
        {
            return;
        }
        std::string text;
        bool alarm = false;
        if (host_->paidUsageDetected())
        {
            text = "Claude: STOPPED - pay-as-you-go reported";
            alarm = true;
        }
        else if (host_->limitReached())
        {
            text = "Claude: LIMIT REACHED" + (resetsAt_.empty() ? std::string() : ", resets " + resetsAt_);
            alarm = true;
        }
        else if (working_)
        {
            text = "Claude: working..." + (tool_.empty() ? std::string() : " (" + tool_ + ")");
        }
        else if (!account_.empty() || !limitUse_.empty())
        {
            text = "Claude: " + account_ + (account_.empty() || limitUse_.empty() ? "" : ", ") + limitUse_;
        }
        status_->setText(text);
        status_->setTextRole(alarm ? "ErrorText" : "");
    }

    void ClaudeController::say(const std::string& line)
    {
        OutputController::append(line);
    }

    void ClaudeController::sayRefusal(claudepanel::Refusal refusal)
    {
        say(std::string("Claude: ") + claudepanel::refusalText(refusal));
        if (panel_)
        {
            panel_->appendNote(claudepanel::refusalText(refusal));
        }
    }

    void ClaudeController::beforeDestruction()
    {
        joinAccountThread();   // before cancelPosts: it posts its answer
        host_->shutdown();
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
        }
        panel_.reset();
        newui::Controller::beforeDestruction();
    }
}
