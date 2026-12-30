#include "ClaudeController.h"

#include "BuildController.h"
#include "ClaudeLogView.h"
#include "ClaudePanel.h"
#include "CommandsController.h"
#include "DebuggerController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "McpController.h"
#include "OutputController.h"

#include <ClassEdits.h>
#include <CppEditor.h>
#include <DesignerEditor.h>
#include <DesignerView.h>
#include <ExplorerModel.h>
#include <Settings.h>
#include <cpptools/projectindex.h>
#include <claudepanel/problem_prompt.h>
#include <paths/paths.h>

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/dialogs.h>
#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/layout.h>
#include <newui/menus.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/textinputdialog.h>
#include <newui/utils.h>

#include <chrono>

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

    ClaudeController::ClaudeController(McpController& mcp, ExplorerController& explorer, BuildController& build,
                                       DebuggerController& debugger)
        : mcp_(mcp), explorer_(explorer), build_(build), debugger_(debugger)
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
            panel_->onSend = [this](const std::string& text) { sendTyped(text); };
            panel_->onRemoveChip = [this](const std::string& key) { removeChip(key); };
            panel_->onInputChanged = [this](const std::wstring& text, std::size_t caret) { onInputChanged(text, caret); };
            panel_->onCompletionPicked = [this](std::size_t index) { pickCompletion(index); };
            panel_->onStop = [this]() { stop(); };
            panel_->onNewConversation = [this]() { newConversation(); };
            panel_->onTryAgain = [this]() { tryAgain(); };
            panel_->onShowUsage = [this]() { showUsage(); };
            panel_->onOpenFile = [this](const std::string& path, int line) { openFile(path, line); };
            panel_->onOpenUrl = [this](const std::string& url) { openUrl(url); };
            panel_->onUndoTurn = [this]() { undoTurn(); };
            panel_->onContinue = [this]() { ask(kContinuePrompt); };
            panel_->onShowConversations = [this]() { showConversationMenu(); };
            panel_->onModelPicked = [this](std::size_t index) { pickModel(index); };
            panel_->onContinueInNew = [this]() { continueInNew(); };
            panel_->onApprovalAnswer = [this](const std::string& id, claudepanel::Approvals::Answer answer) { answerApproval(id, answer); };
            applyAlwaysAllowed();
            fillModels();
            connect(CodeToolsVsix::Settings::instance().onChanged, [this](CodeToolsVsix::Settings&, const std::string& key) {
                if (key == CodeToolsVsix::Settings::kClaudeAlwaysAllow.key)
                {
                    applyAlwaysAllowed();
                }
                if (key == CodeToolsVsix::Settings::kClaudeModels.key)
                {
                    fillModels();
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
        const auto withLook = [](const char* icon, const char* tooltip, Command command) {
            return withTooltip([tooltip = std::string(tooltip)]() { return tooltip; }, withIcon("Images/icons/toolbar/" + std::string(icon) + ".svg", std::move(command)));
        };
        commands.add(withLook("claude-show", "Show Claude", mcpSafe({"view.claude", [this]() { context_->docks->showPanel("claude"); }})));
        commands.add(withTooltip([this]() { return usage_.readout(std::time(nullptr)).tooltip; }, mcpSafe({"view.claudeUsage", [this]() { showUsage(); }})));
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
        commands.add(withLook("ask-claude", "Ask Claude About the Selection", {"claude.askAboutSelection", [this]() { askAboutSelection(nullptr); }}));
        commands.add({"claude.explainSelection", [this]() { askAboutSelection(kExplainPrompt); }});
        commands.add({"claude.fixSelection", [this]() { askAboutSelection(kFixPrompt); }});
        commands.add({"claude.askWhy", [this]() { askWhy(); }});
        context.documents->onEditorContextMenu = [this](CodeToolsVsix::CppEditor& editor) { showEditorMenu(editor); };
        connect(context.documents->onDesignerAskClaude, [this](DocumentsController&, const std::wstring& path, const std::string& text) {
            askAboutDesign(path, text);
            return newui::SyncReturn::Handled;
        });
        debugger_.onAskClaudeWhy = [this]() { askWhy(); };
        // A tab change shows at once, not at the next tick: a chip turning up later moves the panel under the pointer.
        connect(context.documents->onActiveSourceChanged, [this](DocumentsController&, const std::wstring&) {
            refreshChips();
            return newui::SyncReturn::Handled;
        });
        tickChips();
        commands.add(withLook("claude-fix", "Fix the Selected Problem with Claude",
                              {"claude.fixProblem", [this]() { fixProblem(); }, [this]() { return build_.selectedProblem().has_value(); }}));
        commands.add(withLook("claude-fix-errors", "Fix the Build Errors with Claude",
                              {"claude.fixBuildErrors", [this]() { fixBuildErrors(); }, [this]() { return build_.hasErrorsToFix(); }}));
        commands.add(withLook("claude-stop", "Stop Claude", {"claude.stop", [this]() { stop(); }, [this]() { return turnActive(); }}));
        commands.add(withLook("claude-new", "New Claude Conversation",
                              {"claude.newConversation", [this]() { newConversation(); }, [this]() { return !working_; }}));
    }

    ToolbarSpec ClaudeController::toolbar()
    {
        ToolbarReadout usage;
        usage.widest = claudepanel::UsageTracker::kWidestReadout;
        usage.text = [this]() { return usage_.readout(std::time(nullptr)).text; };
        usage.alarm = [this]() { return usage_.readout(std::time(nullptr)).alarm; };
        ToolbarSpec spec;
        spec.id = "claude";
        spec.title = "Claude";
        spec.items = { ToolbarItem::run("view.claude"), ToolbarItem::run("claude.newConversation"), ToolbarItem::separator(),
                       ToolbarItem::run("claude.askAboutSelection"), ToolbarItem::run("claude.fixProblem"),
                       ToolbarItem::run("claude.fixBuildErrors"), ToolbarItem::run("claude.stop"), ToolbarItem::separator(),
                       ToolbarItem::readout("view.claudeUsage", std::move(usage)) };
        return spec;
    }

    bool ClaudeController::turnActive() const
    {
        return working_ || host_->turnRunning() || !pendingPrompt_.empty();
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
        startSent_ = true;
        approvals_.newConversation();   // what was allowed for the last one is not for this one
        showNextApproval();
        host_->setOpenFolder(explorer_.folder());   // Read/Grep/Glob paths are checked against it
        const std::filesystem::path bridge = exeDir() / "codetools_mcp.exe";
        bool cut = false;
        const std::string rules = conventions(cut);
        claudepanel::Message start("start");
        start.str("conversationId", conversationId_)
            .str("bridge", bridge.u8string())
            .str("pipe", newui::wideToUtf8(mcp_.pipeName()))
            .str("cwd", explorer_.folder())
            .num("maxTurns", maxTurns());
        if (!current_.sessionId.empty())
        {
            start.str("resumeSessionId", current_.sessionId);   // the engine's own session: its history comes back
        }
        if (!current_.model.empty())
        {
            start.str("model", current_.model);
        }
        if (!rules.empty())
        {
            start.str("conventions", rules);
            if (panel_ && current_.sessionId.empty())   // said once, when the conversation starts
            {
                char size[32];
                if (rules.size() < 1024)
                {
                    std::snprintf(size, sizeof(size), "%zu bytes", rules.size());
                }
                else
                {
                    std::snprintf(size, sizeof(size), "%.1f KB", static_cast<double>(rules.size()) / 1024.0);
                }
                panel_->appendNote(std::string("The folder's CLAUDE.md is in Claude's instructions (") + size +
                                   (cut ? ", cut to 16 KB" : "") + ")");
            }
        }
        host_->send(start);
    }

    int ClaudeController::maxTurns()
    {
        return CodeToolsVsix::Settings::instance().getInt(CodeToolsVsix::Settings::kClaudeMaxTurns, kMinTurns, kMaxTurns);
    }

    bool ClaudeController::ask(const std::string& prompt, const std::vector<claudepanel::Chip>& chips)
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
        if (expired_)
        {
            const std::string text = "This conversation cannot continue: the engine no longer has it. Use Continue in a new conversation.";
            say("Claude: " + text);
            if (panel_)
            {
                panel_->appendNote(text);
            }
            return false;
        }
        if (!ensureStarted())
        {
            return false;
        }
        lastTyped_ = prompt;
        if (current_.id.empty())
        {
            current_.id = newConversationId();
            current_.created = std::time(nullptr);
            current_.title = claudepanel::ConversationStore::title(prompt);
            if (panel_)
            {
                panel_->setConversationTitle(current_.title);
            }
        }
        say("You: " + prompt);
        if (panel_)
        {
            panel_->appendUser(prompt);
            if (!chips.empty())
            {
                panel_->appendContext(claudepanel::ContextChips::labels(chips), claudepanel::ContextChips::block(chips));
            }
            panel_->setInputNote("");
        }
        const std::string message = claudepanel::ContextChips::message(prompt, chips);
        working_ = true;
        tool_.clear();
        turnEdits_.clear();
        undoable_.clear();   // only the last turn is undone
        commandChanges_ = {};
        commandFiles_ = 0;
        if (panel_)
        {
            panel_->setContinueOffer("");
        }
        showTurnChanges();
        turnText_.clear();
        if (panel_)
        {
            panel_->setBusy(true);
        }
        refreshStatus();
        if (!host_->ready() || !conversationStarted_)
        {
            pendingPrompt_ = message;   // sent on "started"
            if (host_->ready() && !startSent_)
            {
                startConversation();   // else on "ready"
            }
            return true;
        }
        host_->setOpenFolder(explorer_.folder());
        const claudepanel::Refusal r = host_->prompt(conversationId_, message);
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
        // An open tab's text, or a hidden buffer's (a class edit's file nobody opened).
        if (CodeToolsVsix::NativeEditor* buffer = context_->documents->tabs().bufferFor(file.wstring()))
        {
            std::wstring text;
            if (buffer->documentText(text))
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

    // ---- context chips (plan §6) ----

    std::string ClaudeController::shownPath(const std::filesystem::path& file) const
    {
        const std::string folder = explorer_.folder();
        if (!folder.empty() && paths::isUnder(file.wstring(), newui::utf8ToWide(folder)))
        {
            return file.lexically_normal().lexically_relative(std::filesystem::u8path(folder).lexically_normal()).generic_u8string();
        }
        return file.u8string();
    }

    std::optional<ClaudeController::ActiveDocument> ClaudeController::activeDocument() const
    {
        auto* cpp = dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->tabs().activeEditor());
        if (cpp == nullptr || cpp->textControl() == nullptr)
        {
            return std::nullopt;
        }
        ActiveDocument doc;
        doc.path = context_->documents->tabs().activePath();
        if (doc.path.empty())
        {
            return std::nullopt;
        }
        const std::string folder = explorer_.folder();
        doc.underFolder = !folder.empty() && paths::isUnder(doc.path, newui::utf8ToWide(folder));
        doc.shown = shownPath(std::filesystem::path(doc.path));
        const newui::TextFoldingControl& text = *cpp->textControl();
        const std::wstring all = newui::toWideString(text.text());
        auto lineAt = [&all](std::size_t offset) {
            offset = (std::min)(offset, all.size());
            return static_cast<std::size_t>(std::count(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(offset), L'\n')) + 1;
        };
        const newui::text::TextPosition caret = text.caret().position();
        doc.caretLine = lineAt(caret.isValid() ? caret.offset() : 0);
        for (const newui::text::TextRange& range : text.selection().ranges())
        {
            if (range.length() == 0 || range.start() >= all.size())
            {
                continue;
            }
            const std::size_t end = (std::min)(range.end(), all.size());
            claudepanel::ContextChips::Selection sel;
            sel.text = newui::wideToUtf8(all.substr(range.start(), end - range.start()));
            sel.firstLine = lineAt(range.start());
            // A selection that ends at a line's start does not take that line.
            sel.lastLine = lineAt(end > range.start() && all[end - 1] == L'\n' ? end - 1 : end);
            doc.selection = sel;
            break;
        }
        return doc;
    }

    std::vector<claudepanel::ProblemPrompt::Item> ClaudeController::activeProblems(const ActiveDocument& document) const
    {
        std::vector<claudepanel::ProblemPrompt::Item> found;
        const std::string key = newui::normalizePath(newui::wideToUtf8(document.path));
        for (claudepanel::ProblemPrompt::Item& item : claudepanel::ProblemPrompt::items(build_.shownDiagnostics()))
        {
            if (!item.problem.file.empty() && newui::normalizePath(item.problem.file.u8string()) == key)
            {
                found.push_back(std::move(item));
            }
        }
        return found;
    }

    void ClaudeController::tickChips()
    {
        loop_->post(this, [this]() {
            loop_->postDelayed(this, std::chrono::milliseconds(kChipRefreshMs), [this]() {
                refreshChips();
                return false;   // repeats
            });
        });
    }

    void ClaudeController::refreshChips()
    {
        if (!panel_)
        {
            return;
        }
        using claudepanel::ContextChips;
        std::vector<ClaudePanel::ChipRow> rows;
        const std::optional<ActiveDocument> doc = activeDocument();
        // Only the folder's files go unasked (plan §5b); one outside gets in through the user's own selection.
        if (doc && doc->underFolder)
        {
            if (removedAuto_.count(kDocumentChip) == 0)
            {
                std::string label = ContextChips::document(doc->shown, doc->caretLine, std::nullopt).label;
                if (doc->selection)
                {
                    label += " (selection)";
                }
                rows.push_back({kDocumentChip, label});
            }
            const std::size_t problems = removedAuto_.count(kProblemsChip) == 0 ? activeProblems(*doc).size() : 0;
            if (problems > 0)
            {
                rows.push_back({kProblemsChip, std::to_string(problems) + (problems == 1 ? " problem" : " problems")});
            }
        }
        if (removedAuto_.count(kDebugChip) == 0)
        {
            if (const auto stop = debugger_.claudeStop(false, explorer_.folder()))
            {
                rows.push_back({kDebugChip, "Debugger: " + stop->reason});
            }
        }
        for (const HeldChip& held : heldChips_)
        {
            rows.push_back({held.key, held.chip.label + (held.chip.cut ? " (cut)" : "")});
        }
        std::vector<std::string> keys;
        std::vector<std::string> labels;
        for (const ClaudePanel::ChipRow& row : rows)
        {
            keys.push_back(row.key);
            labels.push_back(row.label);
        }
        if (keys != shownChipKeys_ || labels != shownChipLabels_)
        {
            shownChipKeys_ = std::move(keys);
            shownChipLabels_ = std::move(labels);
            panel_->setChips(rows);
        }
    }

    void ClaudeController::removeChip(const std::string& key)
    {
        const auto held = std::find_if(heldChips_.begin(), heldChips_.end(), [&key](const HeldChip& c) { return c.key == key; });
        if (held != heldChips_.end())
        {
            heldChips_.erase(held);
        }
        else
        {
            removedAuto_.insert(key);
        }
        refreshChips();
    }

    void ClaudeController::addChip(const std::string& prefix, claudepanel::Chip chip)
    {
        heldChips_.push_back({prefix + "." + std::to_string(++nextChipId_), std::move(chip)});
        refreshChips();
    }

    std::vector<claudepanel::Chip> ClaudeController::takeChips()
    {
        using claudepanel::ContextChips;
        std::vector<claudepanel::Chip> chips;
        const std::optional<ActiveDocument> doc = activeDocument();
        if (doc && doc->underFolder)
        {
            if (removedAuto_.count(kDocumentChip) == 0)
            {
                chips.push_back(ContextChips::document(doc->shown, doc->caretLine, doc->selection));
            }
            const std::vector<claudepanel::ProblemPrompt::Item> problems = activeProblems(*doc);
            if (!problems.empty() && removedAuto_.count(kProblemsChip) == 0)
            {
                chips.push_back(ContextChips::problems(doc->shown, problems, [this](const std::filesystem::path& file) { return sourceText(file); }));
            }
        }
        if (removedAuto_.count(kDebugChip) == 0)
        {
            if (const auto stop = debugger_.claudeStop(false, explorer_.folder()))
            {
                chips.push_back(ContextChips::debugStop(*stop));
            }
        }
        for (const HeldChip& held : heldChips_)
        {
            chips.push_back(held.chip);
        }
        return chips;
    }

    void ClaudeController::sendTyped(const std::string& text)
    {
        if (ask(text, takeChips()))
        {
            heldChips_.clear();
            removedAuto_.clear();
            refreshChips();
        }
    }

    void ClaudeController::sendNow(const std::string& prompt, std::vector<claudepanel::Chip> chips)
    {
        context_->docks->showPanel("claude");
        if (turnActive())
        {
            for (claudepanel::Chip& chip : chips)
            {
                addChip("waiting", std::move(chip));
            }
            if (panel_)
            {
                panel_->setInputText(prompt);
                panel_->setInputNote(kBusyNote);
            }
            say(std::string("Claude: ") + kBusyNote);
            return;
        }
        ask(prompt, chips);
    }

    std::optional<claudepanel::Chip> ClaudeController::selectionChip() const
    {
        const std::optional<ActiveDocument> doc = activeDocument();
        if (!doc || !doc->selection)
        {
            return std::nullopt;
        }
        return claudepanel::ContextChips::selection(doc->shown, *doc->selection);
    }

    void ClaudeController::askAboutSelection(const char* prompt)
    {
        auto* designer = dynamic_cast<CodeToolsVsix::DesignerEditor*>(context_->documents->tabs().activeEditor());
        if (prompt == nullptr && designer != nullptr && designer->designer() != nullptr)
        {
            askAboutDesign(context_->documents->tabs().activePath(), designer->designer()->selectionText());
            return;
        }
        std::optional<claudepanel::Chip> chip = selectionChip();
        if (!chip)
        {
            context_->status("Select some code in a C++ editor first.");
            return;
        }
        if (prompt != nullptr)
        {
            sendNow(prompt, {std::move(*chip)});
            return;
        }
        context_->docks->showPanel("claude");
        addChip("selection", std::move(*chip));
        if (panel_)
        {
            panel_->focusInput();
        }
    }

    void ClaudeController::askAboutDesign(const std::wstring& path, const std::string& selectionText)
    {
        if (selectionText.empty())
        {
            context_->status("Select something in the Designer first.");
            return;
        }
        context_->docks->showPanel("claude");
        addChip("designer", claudepanel::ContextChips::designerSelection(shownPath(std::filesystem::path(path)), selectionText));
        if (panel_)
        {
            panel_->focusInput();
        }
    }

    void ClaudeController::askWhy()
    {
        const std::optional<claudepanel::ContextChips::Stop> stop = debugger_.claudeStop(true, explorer_.folder());
        if (!stop)
        {
            context_->status("The program is not stopped in the debugger.");
            return;
        }
        sendNow(kWhyPrompt, {claudepanel::ContextChips::debugStop(*stop)});
    }

    void ClaudeController::showEditorMenu(CodeToolsVsix::CppEditor& editor)
    {
        newui::TextFoldingControl* text = editor.textControl();
        if (text == nullptr || editor.windowHandle() == nullptr)
        {
            return;
        }
        bool selected = false;
        for (const newui::text::TextRange& range : text->selection().ranges())
        {
            selected = selected || range.length() > 0;
        }
        newui::MenuItem menu;
        auto add = [this, &menu](const std::string& label, bool enabled, std::function<void()> command) {
            newui::MenuItem* entry = menu.addChild(new newui::MenuItem(label));
            entry->state().setEnabled(enabled);
            entry->onClick.add([this, command](newui::MenuItem&) {
                loop_->post(this, command);   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        };
        add("Cu&t", selected, [text]() { text->cut(); });
        add("&Copy", selected, [text]() { text->copy(); });
        add("&Paste", true, [text]() { text->paste(); });
        menu.addChild(newui::MenuItem::Separator());
        const auto addCommand = [this, &add, &menu](const std::string& label, const std::string& shortcut, const std::string& id) {
            add(label, context_->commands->enabled(id), [this, id]() { context_->commands->run(id); });
            menu.children().back()->setShortcutText(shortcut);
        };
        addCommand("&Go to Definition", "F12", "edit.goToDefinition");
        addCommand("Switch &Header/Source", "Alt+O", "go.headerSource");
        addCommand("Find All &References", "Shift+F12", "edit.findReferences");
        addCommand("Re&name...", "F2", "edit.rename");
        addCommand("Quick Fi&x", "Ctrl+.", "edit.quickFix");
        menu.addChild(newui::MenuItem::Separator());
        const std::string unformatted = CodeToolsVsix::formatUnavailable(context_->documents->tabs().activePath());
        const std::string why = unformatted.empty() ? std::string() : " (" + unformatted + ")";
        addCommand("Format &Document" + why, "Shift+Alt+F", "edit.formatDocument");
        addCommand("Format Se&lection" + why, "Ctrl+K Ctrl+F", "edit.formatSelection");
        menu.addChild(newui::MenuItem::Separator());
        add("&Ask Claude", selected, [this]() { askAboutSelection(nullptr); });
        add("&Explain with Claude", selected, [this]() { askAboutSelection(kExplainPrompt); });
        add("&Fix with Claude", selected, [this]() { askAboutSelection(kFixPrompt); });
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu contextMenu;
        contextMenu.show(editor.windowHandle(), menu, at.x, at.y);
    }

    // ---- @file / @symbol ----

    void ClaudeController::onInputChanged(const std::wstring& text, std::size_t caret)
    {
        using claudepanel::AtCompletion;
        const std::optional<AtCompletion::Query> query = AtCompletion::at(text, caret);
        const std::string folder = explorer_.folder();
        completions_.clear();
        if (!query || query->word.empty() || folder.empty())
        {
            if (panel_ && panel_->completionsShown())
            {
                panel_->showCompletions({});
            }
            return;
        }
        completionQuery_ = *query;
        std::vector<std::string> items;
        const bool both = query->want == AtCompletion::Want::Any;
        const std::size_t limit = both ? AtCompletion::kMaxOffered / 2 : AtCompletion::kMaxOffered;
        if (query->want != AtCompletion::Want::Symbol)
        {
            const std::string word = newui::toLowerCase(query->word);
            const bool reuse = !fileSearchWord_.empty() && !fileSearchCut_ && word.rfind(fileSearchWord_, 0) == 0 &&
                               fileSearchFolder_ == folder;
            if (!reuse)
            {
                fileSearchWord_ = word;
                fileSearchFolder_ = folder;
                fileSearchPaths_.clear();
                fileSearchCut_ = false;
                for (const CodeToolsVsix::ExplorerNode& node : CodeToolsVsix::buildFileSearch(folder, query->word, kMaxFileCandidates).children)
                {
                    if (node.kind == CodeToolsVsix::ExplorerNode::Kind::File)
                    {
                        fileSearchPaths_.push_back(node.path);
                    }
                    else if (node.kind == CodeToolsVsix::ExplorerNode::Kind::Note)
                    {
                        fileSearchCut_ = fileSearchPaths_.size() >= kMaxFileCandidates;
                    }
                }
            }
            for (const AtCompletion::FileItem& file : AtCompletion::files(folder, fileSearchPaths_, query->word, limit))
            {
                items.push_back("file    " + file.relative);
                completions_.push_back({true, file.path, {}});
            }
        }
        if (query->want != AtCompletion::Want::File && explorer_.index() != nullptr)
        {
            for (const cpptools::IndexedSymbol& symbol : explorer_.index()->findSymbols(query->word, limit))
            {
                items.push_back("symbol  " + symbol.qualifiedName + "  " + shownPath(std::filesystem::u8path(symbol.location.file)) +
                                ":" + std::to_string(symbol.location.line));
                completions_.push_back({false, {}, symbol.usr});
            }
        }
        if (panel_)
        {
            panel_->showCompletions(items);
        }
    }

    void ClaudeController::pickCompletion(std::size_t index)
    {
        if (index >= completions_.size() || !panel_)
        {
            return;
        }
        const Completion picked = completions_[index];
        completions_.clear();
        panel_->replaceInput(completionQuery_.start, completionQuery_.length, L"");
        if (picked.file)
        {
            const std::filesystem::path file = std::filesystem::u8path(picked.path);
            addChip("file", claudepanel::ContextChips::file(shownPath(file), sourceText(file)));
            return;
        }
        if (explorer_.index() == nullptr)
        {
            return;
        }
        const std::vector<cpptools::IndexedSymbol> declarations = explorer_.index()->declarationsOf(picked.usr);
        if (!declarations.empty())
        {
            if (std::optional<claudepanel::Chip> chip = symbolChip(declarations.front()))
            {
                addChip("symbol", std::move(*chip));
            }
        }
    }

    std::optional<claudepanel::Chip> ClaudeController::symbolChip(const cpptools::IndexedSymbol& symbol) const
    {
        if (explorer_.index() == nullptr)
        {
            return std::nullopt;
        }
        const std::vector<cpptools::IndexedSymbol> all = explorer_.index()->declarationsOf(symbol.usr);
        const cpptools::IndexedSymbol* declared = nullptr;
        const cpptools::IndexedSymbol* defined = nullptr;
        for (const cpptools::IndexedSymbol& d : all)
        {
            if (d.isDefinition && defined == nullptr)
            {
                defined = &d;
            }
            if (!d.isDefinition && declared == nullptr)
            {
                declared = &d;
            }
        }
        if (declared == nullptr)
        {
            declared = defined != nullptr ? defined : &symbol;
        }
        auto where = [this](const cpptools::IndexedSymbol* d) {
            return d == nullptr ? std::string() : shownPath(std::filesystem::u8path(d->location.file)) + ":" + std::to_string(d->location.line);
        };
        // The declaration's lines, up to the one that ends it (a ';' or a '{'); only from the folder's files.
        std::string text;
        if (const std::optional<std::string> source = sourceText(std::filesystem::u8path(declared->location.file)))
        {
            std::size_t line = 1;
            std::size_t at = 0;
            while (line < declared->location.line && at != std::string::npos)
            {
                at = source->find('\n', at);
                at = at == std::string::npos ? at : at + 1;
                ++line;
            }
            for (std::size_t n = 0; n < kMaxDeclarationLines && at != std::string::npos && at < source->size(); ++n)
            {
                std::size_t end = source->find('\n', at);
                std::string lineText = source->substr(at, end == std::string::npos ? std::string::npos : end - at);
                if (!lineText.empty() && lineText.back() == '\r')
                {
                    lineText.pop_back();
                }
                text += lineText + "\n";
                if (lineText.find_first_of(";{") != std::string::npos)
                {
                    break;
                }
                at = end == std::string::npos ? end : end + 1;
            }
        }
        static constexpr const char* kKinds[] = {"namespace", "class", "struct", "union", "enum", "class template", "function",
                                                 "method", "constructor", "destructor", "field", "variable", "typedef", ""};
        const std::size_t kind = static_cast<std::size_t>(symbol.kind);
        return claudepanel::ContextChips::symbol(symbol.qualifiedName, kind < std::size(kKinds) ? kKinds[kind] : "", text,
                                                 where(declared), where(defined));
    }

    std::string ClaudeController::conventions(bool& cut) const
    {
        cut = false;
        const std::string folder = explorer_.folder();
        if (folder.empty())
        {
            return {};
        }
        const std::optional<std::string> text = sourceText(std::filesystem::u8path(folder) / "CLAUDE.md");
        if (!text || text->empty())
        {
            return {};
        }
        if (text->size() > kMaxConventionsBytes)
        {
            cut = true;
            return claudepanel::ContextChips::cutUtf8(*text, kMaxConventionsBytes);
        }
        return *text;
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
        commandFiles_ = 0;
        showTurnChanges();
        if (panel_)
        {
            panel_->setContinueOffer("");
            panel_->setExpired("");
        }
        // Nothing is started until a prompt is sent: an empty conversation costs nothing and leaves no file.
        claudepanel::StoredConversation fresh;
        fresh.model = current_.model;   // the picked model carries over
        current_ = std::move(fresh);
        expired_ = false;
        conversationStarted_ = false;
        approvals_.newConversation();
        showNextApproval();
        usage_.openConversation({});
        if (panel_)
        {
            panel_->setConversationTitle("");
        }
        fillModels();
        showConversationUsage();
        refreshUsage();
    }

    // ---- conversations (C-5) ----

    namespace
    {
        claudepanel::UsageTracker::Tokens tokensOf(const claudepanel::ConversationUsage& u)
        {
            claudepanel::UsageTracker::Tokens t;
            t.input = u.input;
            t.output = u.output;
            t.cacheRead = u.cacheRead;
            t.cacheWrite = u.cacheCreation;
            t.turns = u.turns;
            t.costUsd = u.costUsd;
            t.hasCost = u.turns > 0;
            return t;
        }

        claudepanel::ConversationUsage usageOf(const claudepanel::UsageTracker::Tokens& t)
        {
            claudepanel::ConversationUsage u;
            u.input = t.input;
            u.output = t.output;
            u.cacheRead = t.cacheRead;
            u.cacheCreation = t.cacheWrite;
            u.turns = t.turns;
            u.costUsd = t.costUsd;
            return u;
        }

        std::string menuText(std::string text)   // '&' would mark an access key
        {
            std::string out;
            for (char c : text)
            {
                out += c;
                if (c == '&')
                {
                    out += '&';
                }
            }
            return out;
        }

        std::string trimmed(const std::string& text)
        {
            const std::size_t first = text.find_first_not_of(" \t\r\n");
            if (first == std::string::npos)
            {
                return {};
            }
            return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
        }
    }

    void ClaudeController::setConversationFolder(const std::filesystem::path& dir, const std::string& identity)
    {
        if (working_)
        {
            stop();
            endTurn();   // its last events are not shown in the next folder's conversation
        }
        store_ = dir.empty() || identity.empty() ? claudepanel::ConversationStore() : claudepanel::ConversationStore(dir, identity);
        std::vector<std::string> notes;
        const std::vector<claudepanel::StoredConversation> all = store_.list(notes);
        for (const std::string& note : notes)
        {
            say("Claude: conversations: " + note);
        }
        if (all.empty())
        {
            newConversation();
            return;
        }
        showStored(all.front());
    }

    void ClaudeController::showStored(const claudepanel::StoredConversation& conversation)
    {
        if (working_)
        {
            sayRefusal(claudepanel::Refusal::TurnRunning);
            return;
        }
        current_ = conversation;
        expired_ = false;
        conversationStarted_ = false;   // resumed with the next prompt, not before
        approvals_.newConversation();   // "Allow for this conversation" is not restored
        showNextApproval();
        usage_.openConversation(tokensOf(current_.usage));
        undoable_.clear();
        commandFiles_ = 0;
        showTurnChanges();
        if (panel_)
        {
            panel_->setContinueOffer("");
            panel_->setExpired("");
            panel_->clearConversation();
            if (!panel_->showConversationJson(current_.blocksJson))
            {
                panel_->appendNote("This conversation's blocks could not be shown.");
            }
            panel_->setConversationTitle(current_.title);
        }
        fillModels();
        showConversationUsage();
        refreshUsage();
    }

    void ClaudeController::saveConversation()
    {
        if (!store_.valid() || current_.id.empty() || !panel_)
        {
            return;
        }
        current_.updated = std::time(nullptr);
        current_.updatedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        current_.usage = usageOf(usage_.conversation());
        current_.blocksJson = panel_->conversationJson();
        std::string error;
        if (!store_.save(current_, error))
        {
            say("Claude: the conversation was not kept: " + error);
        }
    }

    void ClaudeController::showConversationUsage()
    {
        if (panel_)
        {
            panel_->setConversationUsage(usageOf(usage_.conversation()).text());
        }
    }

    void ClaudeController::fillModels()
    {
        models_ = {kDefaultModel};
        const std::string setting = newui::wideToUtf8(CodeToolsVsix::Settings::instance().getString(CodeToolsVsix::Settings::kClaudeModels));
        std::size_t from = 0;
        while (from <= setting.size())
        {
            const std::size_t comma = std::min(setting.find(',', from), setting.size());
            const std::string name = trimmed(setting.substr(from, comma - from));
            if (!name.empty() && std::find(models_.begin(), models_.end(), name) == models_.end())
            {
                models_.push_back(name);
            }
            from = comma + 1;
        }
        if (!current_.model.empty() && std::find(models_.begin(), models_.end(), current_.model) == models_.end())
        {
            models_.push_back(current_.model);   // the conversation's own, even if the setting dropped it
        }
        const auto it = current_.model.empty() ? models_.begin() : std::find(models_.begin(), models_.end(), current_.model);
        if (panel_)
        {
            panel_->setModels(models_, static_cast<std::size_t>(it - models_.begin()));
        }
    }

    void ClaudeController::pickModel(std::size_t index)
    {
        if (index >= models_.size())
        {
            return;
        }
        const std::string model = index == 0 ? std::string() : models_[index];
        if (model == current_.model)
        {
            return;
        }
        current_.model = model;
        if (!current_.id.empty() && !expired_)
        {
            saveConversation();
        }
        if (conversationStarted_ && host_->running())
        {
            host_->send(claudepanel::Message("setModel").str("conversationId", conversationId_).str("model", model));
        }
        const std::string text = "Model: " + (model.empty() ? std::string("the engine's default") : model) + ", from the next turn.";
        say("Claude: " + text);
        if (panel_)
        {
            panel_->appendNote(text);
        }
    }

    void ClaudeController::showConversationMenu()
    {
        if (!panel_ || context_ == nullptr)
        {
            return;
        }
        std::vector<std::string> notes;
        const std::vector<claudepanel::StoredConversation> all = store_.list(notes);
        newui::MenuItem menu;
        auto add = [this, &menu](const std::string& label, bool enabled, bool checked, std::function<void()> command) {
            newui::MenuItem* entry = menu.addChild(new newui::MenuItem(label));
            entry->state().setEnabled(enabled);
            entry->setChecked(checked);
            entry->onClick.add([this, command](newui::MenuItem&) {
                loop_->post(this, command);   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        };
        for (const claudepanel::StoredConversation& c : all)
        {
            const std::string id = c.id;
            add(menuText(c.title.empty() ? std::string("(untitled)") : c.title), !working_, c.id == current_.id, [this, id]() {
                std::string error;
                if (id == current_.id)
                {
                    return;
                }
                if (const std::optional<claudepanel::StoredConversation> c = store_.load(id, error))
                {
                    showStored(*c);
                }
                else
                {
                    say("Claude: that conversation could not be opened: " + error);
                }
            });
        }
        if (all.empty())
        {
            add("No kept conversations", false, false, []() {});
        }
        menu.addChild(newui::MenuItem::Separator());
        add("&New Conversation", !working_, false, [this]() { newConversation(); });
        const bool kept = !current_.id.empty() && store_.valid();
        add("&Rename This Conversation...", kept, false, [this]() { renameConversation(); });
        const std::string id = current_.id;
        add("&Delete This Conversation...", kept && !working_, false, [this, id]() { deleteConversation(id); });
        newui::View* button = panel_->conversationsButton();
        POINT at{};
        if (button != nullptr)
        {
            const newui::Rect r = button->screenBounds();
            at.x = static_cast<LONG>(r.left());
            at.y = static_cast<LONG>(r.bottom());
        }
        else
        {
            ::GetCursorPos(&at);
        }
        newui::ContextMenu contextMenu;
        contextMenu.show(context_->frame->frameHandle(), menu, at.x, at.y);
    }

    void ClaudeController::renameConversation()
    {
        if (current_.id.empty())
        {
            return;
        }
        std::u16string text = newui::utf8ToUtf16(current_.title);
        if (!newui::TextInputDialog::ask(context_->frame, "Rename Conversation", "Title:", text))
        {
            return;
        }
        std::string title = trimmed(newui::utf16ToUtf8(text));
        if (title.empty())
        {
            return;
        }
        if (title.size() > kMaxTitleChars)
        {
            title = claudepanel::ContextChips::cutUtf8(title, kMaxTitleChars);
        }
        current_.title = title;
        if (!expired_)
        {
            saveConversation();
        }
        else
        {
            std::string error;
            if (std::optional<claudepanel::StoredConversation> kept = store_.load(current_.id, error))
            {
                kept->title = title;   // only the title: its blocks stay as they were kept
                store_.save(*kept, error);
            }
        }
        if (panel_)
        {
            panel_->setConversationTitle(title);
        }
    }

    void ClaudeController::deleteConversation(const std::string& id)
    {
        std::string error;
        const std::optional<claudepanel::StoredConversation> c = store_.load(id, error);
        if (!c)
        {
            say("Claude: that conversation could not be read: " + error);
            return;
        }
        auto confirm = [this, c = *c](std::optional<bool> found, const std::string& path) {
            std::string text = "Delete the conversation \"" + c.title + "\"?\n\nIt is removed from this folder's list";
            if (c.sessionId.empty())
            {
                text += ". It never reached Claude, so there is no engine transcript of it.";
            }
            else if (!found)
            {
                text += ".\n\nThe engine's own transcript of it could not be looked up (Claude could not start), so it is left as it is.";
            }
            else if (*found)
            {
                text += ", and the engine's own transcript of it is deleted too:\n" + path;
            }
            else
            {
                text += ".\n\nThe engine's transcript of it could not be found for this engine version, so nothing else is deleted.";
            }
            const bool yes = newui::Dialog::showMessageBox(context_->frame->frameHandle(), text, "codetools", newui::MessageBoxButtons::YesNo,
                                                           newui::MessageBoxIcon::Warning) == newui::DialogResult::Yes;
            if (!yes)
            {
                return;
            }
            if (working_ && c.id == current_.id)
            {
                sayRefusal(claudepanel::Refusal::TurnRunning);
                return;
            }
            if (!store_.remove(c.id))
            {
                say("Claude: the conversation's file could not be deleted.");
                return;
            }
            if (found && *found && host_->running())
            {
                host_->send(claudepanel::Message("deleteSession").str("requestId", "delete").str("sessionId", c.sessionId).str("cwd", explorer_.folder()));
            }
            say("Claude: deleted the conversation \"" + c.title + "\"");
            if (c.id == current_.id)
            {
                newConversation();
            }
        };
        if (c->sessionId.empty())
        {
            confirm(false, std::string());
            return;
        }
        findTranscript(c->sessionId, confirm);
    }

    void ClaudeController::findTranscript(const std::string& sessionId,
                                          std::function<void(std::optional<bool> found, const std::string& path)> done)
    {
        if (!host_->running() && !ensureStarted())
        {
            done(std::nullopt, std::string());
            return;
        }
        lookups_.push_back({"find-" + std::to_string(++nextRequest_), sessionId, std::move(done)});
        sendLookups();
    }

    void ClaudeController::sendLookups()
    {
        if (!host_->ready())
        {
            return;   // on "ready"
        }
        for (Lookup& lookup : lookups_)
        {
            if (!lookup.sessionId.empty())
            {
                host_->send(claudepanel::Message("findSession").str("requestId", lookup.requestId).str("sessionId", lookup.sessionId).str("cwd", explorer_.folder()));
                lookup.sessionId.clear();   // sent
            }
        }
    }

    void ClaudeController::continueInNew()
    {
        if (!panel_ || working_)
        {
            return;
        }
        const std::string title = current_.title;
        const std::string summary = panel_->conversationTranscript(kSummaryBytes);
        newConversation();
        addChip("summary", claudepanel::ContextChips::summary(title, summary));
        panel_->focusInput();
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
        const std::string text = std::move(turnText_);
        turnText_.clear();
        onTurnEnded(*this, text);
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
                for (const CodeToolsVsix::FileChange& edit : turnEdits_)
                {
                    panel_->addFileChange(newui::wideToUtf8(edit.path), edit.before, edit.after);
                }
            }
            undoable_ = std::move(turnEdits_);
            turnEdits_.clear();
        }
        listCommandChanges();
        refreshChips();   // the turn's files may have changed the active tab: settle the layout with the turn row
        showTurnChanges();
        showNextApproval();
        if (panel_)
        {
            panel_->endReply();
            panel_->setBusy(false);
        }
        if (!current_.id.empty() && !expired_)
        {
            saveConversation();
        }
        showConversationUsage();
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
        const claudepanel::UsageTracker::Readout readout = usage_.readout(std::time(nullptr));
        if (shownReadout_ != std::make_pair(readout.text, readout.alarm))
        {
            shownReadout_ = { readout.text, readout.alarm };
            context_->commands->invalidate();
        }
        if (usageText_ == nullptr)
        {
            return;
        }
        // Read-only vetoes model edits too: lifted for the replace.
        usageText_->inputTraits().setReadOnly(false);
        usageText_->model().clear();
        usageText_->model().insert(0, newui::utf8ToUtf16(usage_.report(std::time(nullptr))));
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
        mcp_.setEditObserver([this](unsigned long pid, const CodeToolsVsix::FileChange& change) {
            if (working_ && host_->owns(pid))
            {
                noteEdit(change);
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

    void ClaudeController::noteEdit(const CodeToolsVsix::FileChange& change)
    {
        using Kind = CodeToolsVsix::FileChange::Kind;
        for (auto edit = turnEdits_.begin(); edit != turnEdits_.end(); ++edit)
        {
            if (newui::normalizePath(newui::wideToUtf8(edit->path)) != newui::normalizePath(newui::wideToUtf8(change.path)))
            {
                continue;
            }
            if (edit->kind == Kind::Created && change.kind == Kind::Removed)
            {
                turnEdits_.erase(edit);   // made and taken away again
                return;
            }
            edit->extendTo(change);   // before stays the first edit's, and that it was created
            return;
        }
        turnEdits_.push_back(change);
    }

    void ClaudeController::showTurnChanges()
    {
        if (!panel_)
        {
            return;
        }
        const auto files = [](std::size_t count) { return std::to_string(count) + (count == 1 ? " file" : " files"); };
        // The files are listed in the conversation, Claude's own edits with their diffs.
        std::string text = undoable_.empty() ? std::string() : "Changed " + files(undoable_.size());
        if (commandFiles_ > 0)
        {
            text += (text.empty() ? "" : "; ") + files(commandFiles_) + " changed by a command";
        }
        panel_->setTurnChanges(text, !undoable_.empty());
    }

    void ClaudeController::commandFinished(unsigned long pid, const FolderChanges& changes)
    {
        if (!host_->owns(pid))
        {
            return;
        }
        for (const FolderChanges::File& file : changes.files)
        {
            const auto same = [&file](const FolderChanges::File& there) { return there.path == file.path; };
            const auto there = std::find_if(commandChanges_.files.begin(), commandChanges_.files.end(), same);
            if (there != commandChanges_.files.end())
            {
                there->deleted = file.deleted;
            }
            else
            {
                commandChanges_.files.push_back(file);
            }
        }
        commandChanges_.incomplete = commandChanges_.incomplete || changes.incomplete;
        if (!working_)   // it went on after its turn
        {
            listCommandChanges();
            showTurnChanges();
        }
    }

    void ClaudeController::listCommandChanges()
    {
        const FolderChanges changes = std::move(commandChanges_);
        commandChanges_ = {};
        if (changes.files.empty() && !changes.incomplete)
        {
            return;
        }
        const std::filesystem::path folder = std::filesystem::u8path(explorer_.folder());
        std::string names;
        for (std::size_t i = 0; i < changes.files.size() && i < kMaxCommandFilesNamed; ++i)
        {
            const FolderChanges::File& file = changes.files[i];
            const std::filesystem::path relative = file.path.lexically_relative(folder);
            names += (i == 0 ? "" : ", ") + (relative.empty() ? file.path : relative).u8string() + (file.deleted ? " (deleted)" : "");
        }
        if (changes.files.size() > kMaxCommandFilesNamed)
        {
            names += " and " + std::to_string(changes.files.size() - kMaxCommandFilesNamed) + " more";
        }
        std::string note = "Changed by a command (Undo this turn leaves these): " + (names.empty() ? std::string("nothing found") : names) + ".";
        if (changes.incomplete)
        {
            note += " Too much changed at once to follow it all: deleted files may be missing.";
        }
        commandFiles_ += changes.files.size();
        say("Claude: " + note);
        if (panel_)
        {
            panel_->appendNote(note);
        }
    }

    void ClaudeController::undoTurn()
    {
        if (working_ || undoable_.empty())
        {
            return;
        }
        std::string restored;
        std::string deleted;
        std::string skipped;
        for (const CodeToolsVsix::FileChange& edit : undoable_)
        {
            const std::string name = std::filesystem::path(edit.path).filename().u8string();
            if (edit.kind == CodeToolsVsix::FileChange::Kind::Created)
            {
                CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
                if (!CodeToolsVsix::createdAsLeft(tabs.bufferFor(edit.path), edit))
                {
                    skipped += (skipped.empty() ? "" : ", ") + name + " (changed since)";
                    continue;
                }
                if (const std::optional<std::size_t> open = tabs.find(edit.path))
                {
                    tabs.close(*open);
                }
                CodeToolsVsix::removeCreated(edit);
                deleted += (deleted.empty() ? "" : ", ") + name;
                continue;
            }
            CodeToolsVsix::NativeEditor* editor = context_->documents->openAt(edit.path, 1, 1);
            std::wstring now;
            if (editor == nullptr || !editor->documentText(now))
            {
                skipped += (skipped.empty() ? "" : ", ") + name + " (cannot open)";
                continue;
            }
            // The class edits' check and restore (ClassEdits.h): only what differs is replaced.
            if (!CodeToolsVsix::unchangedSince(*editor, edit))
            {
                skipped += (skipped.empty() ? "" : ", ") + name + " (changed since)";
                continue;
            }
            if (CodeToolsVsix::restoreBefore(*editor, edit))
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
        note += !restored.empty() ? ": restored " + restored + " (not saved)" : deleted.empty() ? ": nothing restored" : ":";
        note += deleted.empty() ? "" : (restored.empty() ? " deleted " : ", deleted ") + deleted;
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
        contextText_->model().insert(0, newui::utf8ToUtf16(contextView_.report()));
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
            if (!pendingPrompt_.empty() && !startSent_)
            {
                startConversation();   // lazily: only a prompt starts a conversation
            }
            sendLookups();
        }
        else if (type == "sessionFound")
        {
            const std::string id = field(e, "requestId");
            const auto it = std::find_if(lookups_.begin(), lookups_.end(), [&id](const Lookup& l) { return l.requestId == id; });
            if (it != lookups_.end())
            {
                auto done = std::move(it->done);
                lookups_.erase(it);
                const json5::value found = value(e, "found");
                done(found.is_boolean() && found.get_bool(), field(e, "path"));
            }
        }
        else if (type == "sessionDeleted")
        {
            const json5::value deleted = value(e, "deleted");
            if (!(deleted.is_boolean() && deleted.get_bool()))
            {
                say("Claude: the engine's transcript was not deleted: " + field(e, "text"));
            }
        }
        else if (type == "modelSet")
        {
            say("Claude: model " + (field(e, "model").empty() ? std::string(kDefaultModel) : field(e, "model")));
        }
        else if (type == "started")
        {
            startSent_ = false;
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
            turnText_ += field(e, "text");
            if (panel_)
            {
                panel_->appendAssistant(field(e, "text"));
            }
        }
        else if (type == "tool")
        {
            turnText_.clear();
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
            if (!field(e, "sessionId").empty())
            {
                current_.sessionId = field(e, "sessionId");   // what the next start resumes
            }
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
        else if (type == "error" && field(e, "kind") == "sessionNotFound")
        {
            // Resuming failed: nothing was sent. The conversation stays as it was kept, and readable.
            startSent_ = false;
            expired_ = true;
            const std::string typed = lastTyped_;
            endTurn();
            std::string error;
            if (const std::optional<claudepanel::StoredConversation> kept = store_.load(current_.id, error); kept && panel_)
            {
                panel_->showConversationJson(kept->blocksJson);
            }
            const std::string text = "Claude can't continue this conversation: the engine no longer has it. It stays readable here.";
            say("Claude: " + text);
            if (panel_)
            {
                panel_->appendNote(text + " Your prompt is back in the input box.");
                panel_->setExpired("The engine no longer has this conversation.");
                panel_->setInputText(typed);
            }
        }
        else if (type == "error" && field(e, "kind") == "engineMissing")
        {
            // Nothing was sent; the next prompt looks for Claude Code again.
            startSent_ = false;
            const std::string typed = pendingPrompt_.empty() ? std::string() : lastTyped_;
            endTurn();
            say("Claude: " + field(e, "text"));
            if (panel_)
            {
                panel_->appendNote(field(e, "text"));
                panel_->setInputText(typed);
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
            startSent_ = false;
            std::vector<Lookup> failed = std::move(lookups_);
            lookups_.clear();
            for (Lookup& lookup : failed)
            {
                lookup.done(std::nullopt, std::string());
            }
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
        context_->commands->invalidate();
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
