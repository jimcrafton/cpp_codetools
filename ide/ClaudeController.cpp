#include "ClaudeController.h"

#include "BuildController.h"
#include "ClaudeLogView.h"
#include "ClaudePanel.h"
#include "CommandsController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "McpController.h"
#include "OutputController.h"

#include <Settings.h>
#include <claudepanel/problem_prompt.h>
#include <paths/paths.h>

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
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

    ClaudeController::ClaudeController(McpController& mcp, ExplorerController& explorer, BuildController& build)
        : mcp_(mcp), explorer_(explorer), build_(build)
    {
        host_ = std::make_unique<claudepanel::SidecarHost>([this](const claudepanel::SidecarEvent& e) {
            if (loop_ != nullptr)
            {
                const auto arrived = claudepanel::MessageLog::Clock::now();
                loop_->post(this, [this, e, arrived]() {
                    log_.onEvent(e, arrived);
                    scheduleLogRefresh();
                    onEvent(e);
                });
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
            panel_->onOpenFile = [this](const std::string& path, int line) { openFile(path, line); };
            panel_->onOpenUrl = [this](const std::string& url) { openUrl(url); };
            panel_->onUndoTurn = [this]() { undoTurn(); };
            panel_->onContinue = [this]() { ask(kContinuePrompt); };
            panel_->onApprovalAnswer = [this](const std::string& id, claudepanel::Approvals::Answer answer) { answerApproval(id, answer); };
            applyAlwaysAllowed();
            connect(CodeToolsVsix::Settings::instance().onChanged, [this](CodeToolsVsix::Settings&, const std::string& key) {
                if (key == CodeToolsVsix::Settings::kClaudeAlwaysAllow.key)
                {
                    applyAlwaysAllowed();
                }
                return newui::SyncReturn::Handled;
            });
        }
        newui::PanelSpec spec;
        spec.id = "claude";
        spec.title = "Claude";
        spec.side = newui::DockSide::Right;
        spec.panel = panel;
        context.docks->add(spec);
        bindUsagePanel();
        bindLogPanel();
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
        commands.add(mcpSafe({"view.claudeLog", [this]() { context_->docks->showPanel("claudeLog"); }}));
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
        commands.add({"claude.fixProblem", [this]() { fixProblem(); }});
        commands.add({"claude.fixBuildErrors", [this]() { fixBuildErrors(); }});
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
        approvals_.newConversation();   // what was allowed for the last one is not for this one
        showNextApproval();
        host_->setOpenFolder(explorer_.folder());   // Read/Grep/Glob paths are checked against it
        const std::filesystem::path bridge = exeDir() / "codetools_mcp.exe";
        host_->send(claudepanel::Message("start")
                        .str("conversationId", conversationId_)
                        .str("bridge", bridge.u8string())
                        .str("pipe", newui::wideToUtf8(mcp_.pipeName()))
                        .str("cwd", explorer_.folder())
                        .num("maxTurns", maxTurns()));
    }

    int ClaudeController::maxTurns()
    {
        return CodeToolsVsix::Settings::instance().getInt(CodeToolsVsix::Settings::kClaudeMaxTurns, kMinTurns, kMaxTurns);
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
        turnEdits_.clear();
        undoable_.clear();   // only the last turn is undone
        if (panel_)
        {
            panel_->setContinueOffer("");
        }
        showTurnChanges();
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

    void ClaudeController::fixProblem()
    {
        using claudepanel::ProblemPrompt;
        const std::vector<ProblemPrompt::Item> items = ProblemPrompt::items(build_.shownDiagnostics());
        const std::optional<std::size_t> row = build_.selectedProblem();
        if (!row || *row >= items.size())
        {
            context_->docks->showPanel("problems");
            context_->status("Select a problem to fix first.");
            return;
        }
        askToFix(ProblemPrompt::fixOne(items[*row], [this](const std::filesystem::path& file) { return sourceText(file); }));
    }

    void ClaudeController::fixBuildErrors()
    {
        using claudepanel::ProblemPrompt;
        if (build_.session().status().running)
        {
            context_->status("A build is running: wait for it to finish.");
            return;
        }
        const std::string prompt = ProblemPrompt::fixErrors(ProblemPrompt::items(build_.shownDiagnostics()),
                                                            [this](const std::filesystem::path& file) { return sourceText(file); });
        if (prompt.empty())
        {
            context_->status("The last build has no errors to fix.");
            return;
        }
        askToFix(prompt);
    }

    void ClaudeController::askToFix(const std::string& prompt)
    {
        context_->docks->showPanel("claude");
        // Tool output may not be UTF-8, which the sidecar's protocol needs: what is not is replaced.
        ask(newui::wideToUtf8(newui::utf8ToWide(prompt)));
    }

    std::optional<std::string> ClaudeController::sourceText(const std::filesystem::path& file) const
    {
        static constexpr std::uintmax_t kMaxSourceBytes = 8u << 20;
        const std::string folder = explorer_.folder();
        const paths::CheckedPath checked = paths::CheckedPath::check(file.wstring());
        if (folder.empty() || !checked.isLocal() || !paths::isUnder(checked, paths::CheckedPath::check(newui::utf8ToWide(folder))))
        {
            return std::nullopt;
        }
        const std::string key = newui::normalizePath(file.u8string());
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            std::wstring text;
            if (newui::normalizePath(newui::wideToUtf8(tabs.pathAt(i))) == key && tabs.editorAt(i) != nullptr &&
                tabs.editorAt(i)->documentText(text))
            {
                return newui::wideToUtf8(text);
            }
        }
        std::error_code ec;
        const std::filesystem::path target = checked.target();
        const std::uintmax_t size = std::filesystem::file_size(target, ec);
        if (ec || size > kMaxSourceBytes)
        {
            return std::nullopt;
        }
        std::ifstream in(target, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!in && !in.eof())
        {
            return std::nullopt;
        }
        if (text.rfind("\xEF\xBB\xBF", 0) == 0)
        {
            text.erase(0, 3);
        }
        return text;
    }

    void ClaudeController::stop()
    {
        denyWaiting("The user stopped the turn.");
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
        undoable_.clear();
        showTurnChanges();
        if (panel_)
        {
            panel_->setContinueOffer("");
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
        approvals_.clearQueue();   // the sidecar stops waiting when its turn ends
        for (const auto& [id, call] : running_)
        {
            logTool(call, call.denied ? "denied" : "unfinished", -1.0);
        }
        running_.clear();
        if (!turnEdits_.empty())
        {
            if (panel_)
            {
                for (const TurnEdit& edit : turnEdits_)
                {
                    panel_->addFileChange(newui::wideToUtf8(edit.path), edit.before, edit.after);
                }
            }
            undoable_ = std::move(turnEdits_);
            turnEdits_.clear();
        }
        showTurnChanges();
        showNextApproval();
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
            contextText_ = body->findView<newui::TextControl>("claudeContextText");
            if (auto* tabs = body->findView<newui::TabControl>("claudeUsageTabs"))
            {
                tabs->useFluentStyle(true);
            }
            if (auto* refreshContextButton = body->findView<newui::Button>("claudeContextRefreshButton"))
            {
                refreshContextButton->onClick.add([this](newui::Control&) {
                    requestContext();
                    return newui::SyncReturn::Handled;
                });
            }
            usageNote_ = body->findView<newui::Label>("claudeUsageNote");
            if (auto* refresh = body->findView<newui::Button>("claudeUsageRefreshButton"))
            {
                refresh->onClick.add([this](newui::Control&) {
                    refreshAccount(true, 0);
                    return newui::SyncReturn::Handled;
                });
            }
            for (const char* name : {"claudeUsageScroll", "claudeContextScroll"})
            {
                if (auto* scroll = body->findView<newui::ScrollView>(name))
                {
                    scroll->vBar()->useFluentStyle(true);
                    scroll->hBar()->useFluentStyle(true);
                }
            }
        }
        newui::PanelSpec spec;
        spec.id = "claudeUsage";
        spec.title = "Claude Usage";
        spec.side = newui::DockSide::Right;
        spec.panel = panel;
        context_->docks->add(spec);
        refreshUsage();
        refreshContext();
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

    void ClaudeController::openFile(const std::string& path, int line)
    {
        std::filesystem::path file = newui::utf8ToWide(path);
        if (file.is_relative() && !explorer_.folder().empty())
        {
            file = std::filesystem::path(newui::utf8ToWide(explorer_.folder())) / file;
        }
        // Only files on this computer: opening one on a share would send the Windows sign-in there.
        const paths::CheckedPath checked = paths::CheckedPath::check(file.wstring());
        if (!checked.isLocal())
        {
            say("Claude: not opening " + path + ": only files on this computer are opened.");
            return;
        }
        if (context_->documents->openAt(file.wstring(), line > 0 ? static_cast<std::size_t>(line) : 1, 1) == nullptr)
        {
            say("Claude: could not open " + path + ".");
        }
    }

    void ClaudeController::openUrl(const std::string& url)
    {
        if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0)
        {
            say("Claude: not opening " + url + ": only http and https links are opened.");
            return;
        }
        ::ShellExecuteW(nullptr, L"open", newui::utf8ToWide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    void ClaudeController::bindLogPanel()
    {
        auto* panel = new newui::Panel("claudeLog", "Claude Log", newui::PanelBody::Fill);
        if (newui::SubView* body = loadPanelBody("claudelog"))
        {
            panel->body().addChild(body);
            logView_ = std::make_unique<ClaudeLogView>(*body, log_);
            if (auto* folder = body->findView<newui::Button>("claudeLogFolderButton"))
            {
                folder->setEnabled(toolLog_ != nullptr);
                folder->onClick.add([this](newui::Control&) {
                    if (toolLog_)
                    {
                        std::error_code ec;
                        std::filesystem::create_directories(toolLog_->folder(), ec);
                        ::ShellExecuteW(nullptr, L"open", toolLog_->folder().wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    }
                    return newui::SyncReturn::Handled;
                });
            }
        }
        newui::PanelSpec spec;
        spec.id = "claudeLog";
        spec.title = "Claude Log";
        spec.side = newui::DockSide::Bottom;
        spec.panel = panel;
        context_->docks->add(spec);

        // The IDE tools the panel's agent calls: its codetools_mcp bridge runs in the sidecar's job. Other MCP clients
        // (a Claude Code in a terminal, say) are not this conversation's and are left out.
        mcp_.setCallObserver([this](const mcp::ClientProcess& caller, const std::string& tool, const std::string& args,
                                    const std::string& reply, bool failed) {
            if (!host_->owns(caller.pid))
            {
                return;
            }
            const auto now = claudepanel::MessageLog::Clock::now();
            loop_->post(this, [this, tool, args, reply, failed, now]() {
                log_.addMcpCall(tool, args, reply, failed, now);
                scheduleLogRefresh();
            });
        });
        // The panel's card asks about its file reads outside the folder (the sidecar's path gate): no second question.
        mcp_.setAskedElsewhere([this](unsigned long pid) { return host_->owns(pid); });
        mcp_.setEditObserver([this](unsigned long pid, const std::wstring& path, const std::wstring& before, const std::wstring& after) {
            if (working_ && host_->owns(pid))
            {
                noteEdit(path, before, after);
            }
        });
        // Ask once, not twice (plan §5): the IDE's bar asks about these calls; the panel only says where to answer.
        mcp_.setAskObserver([this](unsigned long pid, const std::string& question) {
            if (!question.empty() && !host_->owns(pid))
            {
                return;
            }
            if (question.empty() && !ideAsking_)
            {
                return;
            }
            ideAsking_ = !question.empty();
            if (panel_)
            {
                panel_->setIdeWaiting(question);
            }
            refreshStatus();
        });
    }

    void ClaudeController::onApprove(const claudepanel::SidecarEvent& e)
    {
        claudepanel::Approvals::Request request;
        request.id = field(e, "requestId");
        request.tool = field(e, "tool");
        request.summary = field(e, "summary");
        const json5::value input = value(e, "input");
        request.inputJson = input.is_object() ? mcp::valueText(input) : std::string("{}");
        const json5::value outside = value(e, "outsideFolder");
        request.outsideFolder = outside.is_boolean() && outside.get_bool();
        if (claudepanel::Approvals::ideTool(request.tool) == "run_command")
        {
            const json5::value id = input.is_object() ? mcp::jget(input, "id") : json5::value();
            const std::string command = id.is_string() ? id.get_c_str() : std::string();
            request.commandSafe = context_->commands->has(command) && context_->commands->safeForMcp(command);
        }
        const std::string tool = request.tool;
        std::string reason;
        switch (approvals_.onApprove(std::move(request), reason))
        {
        case claudepanel::Approvals::Action::Allow:
            sendApproval(field(e, "requestId"), "allow", reason.empty() ? "rule: allowed without asking" : reason);
            decided(tool, reason.empty() ? "rule: allowed without asking" : reason, false);
            break;
        case claudepanel::Approvals::Action::Deny:
            sendApproval(field(e, "requestId"), "deny", "rule: denied without asking", reason);
            say("Claude: [denied] " + tool + ": " + reason);
            decided(tool, "rule: " + reason, true);
            if (panel_)
            {
                panel_->appendNote("denied " + tool + ": " + reason);
            }
            break;
        case claudepanel::Approvals::Action::Ask:
            say("Claude: asking you about " + tool);
            showNextApproval();
            break;
        }
    }

    void ClaudeController::answerApproval(const std::string& requestId, claudepanel::Approvals::Answer answer)
    {
        using Answer = claudepanel::Approvals::Answer;
        const claudepanel::Approvals::Request* asked = nullptr;
        for (const claudepanel::Approvals::Request& r : approvals_.waiting())
        {
            if (r.id == requestId)
            {
                asked = &r;
            }
        }
        if (asked == nullptr)
        {
            return;
        }
        const bool always = answer == Answer::AllowAlways && claudepanel::Approvals::offersAlways(*asked);
        const bool conversation = !always && answer == Answer::AllowForConversation && claudepanel::Approvals::offersConversation(*asked);
        const std::string tool = asked->tool;
        const std::string action = claudepanel::Approvals::action(*asked);
        const std::string group = asked->group;
        approvals_.answer(requestId, answer);
        std::string note;
        if (answer == Answer::Deny)
        {
            sendApproval(requestId, "deny", "user: deny", "The user denied this.");
            note = "You denied: ";
            decided(tool, "user: deny", true);
        }
        else if (always)
        {
            sendApproval(requestId, "allowSession", "user: always allow");
            note = saveAlwaysAllowed(group) ? "You always allow in this folder: " : "You allowed until codetools closes (it could not be saved): ";
            decided(tool, "user: always allow", false);
        }
        else if (conversation)
        {
            sendApproval(requestId, "allowSession", "user: allow for this conversation");
            note = "You allowed for this conversation: ";
            decided(tool, "user: allow for this conversation", false);
        }
        else
        {
            sendApproval(requestId, "allow", "user: allow once");
            note = "You allowed once: ";
            decided(tool, "user: allow once", false);
        }
        say("Claude: " + note + tool);
        if (panel_)
        {
            panel_->appendNote(note + action);
        }
        showNextApproval();
    }

    void ClaudeController::noteEdit(const std::wstring& path, const std::wstring& before, const std::wstring& after)
    {
        for (TurnEdit& edit : turnEdits_)
        {
            if (newui::normalizePath(newui::wideToUtf8(edit.path)) == newui::normalizePath(newui::wideToUtf8(path)))
            {
                edit.after = after;   // before stays the first edit's
                return;
            }
        }
        turnEdits_.push_back(TurnEdit{path, before, after});
    }

    void ClaudeController::showTurnChanges()
    {
        if (!panel_)
        {
            return;
        }
        if (undoable_.empty())
        {
            panel_->setTurnChanges("");
            return;
        }
        // The files are listed in the conversation, with their diffs.
        panel_->setTurnChanges("Changed " + std::to_string(undoable_.size()) + (undoable_.size() == 1 ? " file" : " files"));
    }

    void ClaudeController::undoTurn()
    {
        if (working_ || undoable_.empty())
        {
            return;
        }
        std::string restored;
        std::string skipped;
        for (const TurnEdit& edit : undoable_)
        {
            const std::string name = std::filesystem::path(edit.path).filename().u8string();
            CodeToolsVsix::NativeEditor* editor = context_->documents->openAt(edit.path, 1, 1);
            std::wstring now;
            if (editor == nullptr || !editor->documentText(now))
            {
                skipped += (skipped.empty() ? "" : ", ") + name + " (cannot open)";
                continue;
            }
            if (now != edit.after)
            {
                skipped += (skipped.empty() ? "" : ", ") + name + " (changed since)";
                continue;
            }
            if (editor->replaceDocumentText(0, now.size(), edit.before))
            {
                restored += (restored.empty() ? "" : ", ") + name;
            }
            else
            {
                skipped += (skipped.empty() ? "" : ", ") + name + " (read-only)";
            }
        }
        context_->documents->tabs().refreshTitles();
        undoable_.clear();
        showTurnChanges();
        std::string note = "Undid the last turn";
        note += restored.empty() ? ": nothing restored" : ": restored " + restored + " (not saved)";
        if (!skipped.empty())
        {
            note += "; left " + skipped;
        }
        say("Claude: " + note);
        if (panel_)
        {
            panel_->appendNote(note);
        }
    }

    void ClaudeController::setToolLogFolder(const std::filesystem::path& folder)
    {
        toolLog_ = folder.empty() ? nullptr : std::make_unique<claudepanel::ToolLog>(folder);
        if (toolLog_)
        {
            toolLog_->prune(claudepanel::ToolLog::Clock::now());
        }
    }

    void ClaudeController::decided(const std::string& tool, const std::string& policy, bool denied)
    {
        RunningTool* newest = nullptr;
        for (auto& [id, call] : running_)
        {
            if (call.tool == tool && (newest == nullptr || call.started >= newest->started))
            {
                newest = &call;
            }
        }
        if (newest != nullptr)
        {
            newest->policy = policy;
            newest->denied = denied;
        }
        if (denied && panel_)
        {
            panel_->toolDenied(tool);
        }
    }

    void ClaudeController::logTool(const RunningTool& call, const std::string& outcome, double seconds)
    {
        if (!toolLog_)
        {
            return;
        }
        claudepanel::ToolLog::Record record;
        record.time = claudepanel::ToolLog::Clock::now();
        record.conversation = conversationId_;
        record.tool = call.tool;
        record.argsJson = call.argsJson;
        record.outcome = outcome;
        record.policy = call.policy;
        record.seconds = seconds;
        if (!toolLog_->append(record))
        {
            say("Claude: could not write the tool log in " + toolLog_->folder().u8string());
        }
    }

    void ClaudeController::setFolderAlwaysAllowed(const std::string& groups)
    {
        folderAllowed_ = groups;
        applyAlwaysAllowed();
    }

    void ClaudeController::applyAlwaysAllowed()
    {
        approvals_.setAlwaysAllowed(newui::wideToUtf8(CodeToolsVsix::Settings::instance().getString(CodeToolsVsix::Settings::kClaudeAlwaysAllow)) +
                                    "," + folderAllowed_);
    }

    bool ClaudeController::saveAlwaysAllowed(const std::string& group)
    {
        folderAllowed_ += (folderAllowed_.empty() ? "" : ", ") + group;
        const std::string file = onAlwaysAllowedChanged ? onAlwaysAllowedChanged(folderAllowed_) : std::string();
        if (file.empty())
        {
            say("Claude: no folder is open or its state could not be written, so Always allow lasts until codetools closes");
            return false;
        }
        say("Claude: always allowing " + folderAllowed_ + " in this folder (saved in " + file + ")");
        return true;
    }

    void ClaudeController::sendApproval(const std::string& requestId, const char* decision, const std::string& policy, const std::string& message)
    {
        claudepanel::Message m("approval");
        m.str("requestId", requestId).str("decision", decision).str("policy", policy);
        if (!message.empty())
        {
            m.str("message", message);
        }
        host_->send(m);
    }

    void ClaudeController::showNextApproval()
    {
        if (panel_)
        {
            panel_->showApproval(approvals_.current(), approvals_.waiting().size());
        }
        refreshStatus();
    }

    void ClaudeController::denyWaiting(const std::string& why)
    {
        for (const claudepanel::Approvals::Request& r : approvals_.waiting())
        {
            sendApproval(r.id, "deny", "turn stopped", why);
            decided(r.tool, "turn stopped", true);
        }
        approvals_.clearQueue();
        showNextApproval();
    }

    void ClaudeController::scheduleLogRefresh()
    {
        if (logRefreshPosted_ || !logView_)
        {
            return;
        }
        logRefreshPosted_ = true;
        loop_->post(this, [this]() {
            logRefreshPosted_ = false;
            if (logView_)
            {
                logView_->refresh();
            }
        });
    }

    void ClaudeController::refreshContext()
    {
        if (contextText_ == nullptr)
        {
            return;
        }
        contextText_->inputTraits().setReadOnly(false);
        contextText_->model().clear();
        contextText_->model().insert(0, newui::utf8ToWide(contextView_.report()));
        contextText_->inputTraits().setReadOnly(true);
    }

    void ClaudeController::requestContext()
    {
        // Never starts the sidecar: with none running there is no context to read.
        const claudepanel::Refusal r = host_->running() ? host_->send(claudepanel::Message("contextRequest"))
                                                        : claudepanel::Refusal::NotRunning;
        if (r != claudepanel::Refusal::None)
        {
            contextView_.setError(std::string(claudepanel::refusalText(r)) +
                                      " The context is read from a running conversation.", std::time(nullptr));
            refreshContext();
        }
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
        contextView_.onEvent(e, std::time(nullptr));
        if (type == "rateLimit" || type == "limitReached" || type == "account" || type == "started" ||
            type == "turnEnd")
        {
            refreshUsage();
        }
        if (type == "context" || type == "started")
        {
            refreshContext();
        }
        if (type == "context" && panel_)
        {
            const json5::value usage = value(e, "usage");
            const json5::value total = usage.is_object() ? mcp::jget(usage, "totalTokens") : json5::value();
            const json5::value max = usage.is_object() ? mcp::jget(usage, "maxTokens") : json5::value();
            if (total.is_number() && max.is_number())
            {
                panel_->setContextUse(static_cast<std::int64_t>(total.get<double>()), static_cast<std::int64_t>(max.get<double>()));
            }
        }
        else if (type == "started" && panel_)
        {
            panel_->setContextUse(0, 0);   // a new conversation: nothing known yet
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
            const std::string id = field(e, "toolUseId");
            if (!field(e, "name").empty())
            {
                tool_ = field(e, "name");
                say("Claude: [tool] " + tool_);
                if (panel_)
                {
                    const json5::value input = e.message ? mcp::jget(e.message->doc(), "input") : json5::value();
                    panel_->toolStarted(id, tool_, input.is_object() ? mcp::valueText(input) : std::string("{}"));
                }
                RunningTool call;
                call.tool = tool_;
                const json5::value input = e.message ? mcp::jget(e.message->doc(), "input") : json5::value();
                call.argsJson = input.is_object() ? mcp::valueText(input) : std::string("{}");
                call.started = std::chrono::steady_clock::now();
                running_[id] = std::move(call);
                refreshStatus();
            }
            else
            {
                const json5::value failedValue = e.message ? mcp::jget(e.message->doc(), "isError") : json5::value();
                const bool failed = failedValue.is_boolean() && failedValue.get_bool();
                double seconds = -1.0;
                if (const auto it = running_.find(id); it != running_.end())
                {
                    seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - it->second.started).count();
                    logTool(it->second, it->second.denied ? "denied" : failed ? "failed" : "ok", it->second.denied ? -1.0 : seconds);
                    running_.erase(it);
                }
                if (panel_)
                {
                    panel_->toolFinished(id, field(e, "result"), failed, seconds);
                }
            }
        }
        else if (type == "approve")
        {
            onApprove(e);
        }
        else if (type == "approvalTimedOut")
        {
            if (approvals_.remove(field(e, "requestId")))
            {
                say("Claude: no answer in time, denied");
                if (panel_)
                {
                    panel_->appendNote("no answer in time, so it was denied");
                }
                showNextApproval();
            }
        }
        else if (type == "pathDenied")
        {
            // Not local (a share, network drive, device or URL): refused without asking (plan §5b).
            say("Claude: [denied] " + field(e, "tool") + ": " + field(e, "text"));
            decided(field(e, "tool"), "path gate: " + field(e, "text"), true);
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
            if (reason == "maxTurns" && panel_)
            {
                const std::string text = "Claude stopped after " + std::to_string(maxTurns()) +
                                         " steps, the limit for one prompt (claude.maxTurns in your settings).";
                say("Claude: " + text);
                panel_->appendNote(text);
                panel_->setContinueOffer("Stopped at the step limit (" + std::to_string(maxTurns()) + ").");
            }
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
        else if (approvals_.current() != nullptr || ideAsking_)
        {
            text = "Claude: waiting for your answer";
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
        mcp_.setCallObserver(nullptr);   // it posts too
        mcp_.setAskObserver(nullptr);
        mcp_.setAskedElsewhere(nullptr);
        mcp_.setEditObserver(nullptr);
        host_->shutdown();
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
        }
        panel_.reset();
        logView_.reset();
        newui::Controller::beforeDestruction();
    }
}
