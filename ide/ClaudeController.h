#pragma once

#include "IdeContext.h"
#include "ToolbarsController.h"
#include "terminal/FolderWatch.h"

#include <claudepanel/approvals.h>
#include <claudepanel/at_completion.h>
#include <claudepanel/context_chips.h>
#include <claudepanel/conversation_store.h>
#include <claudepanel/sidecar_host.h>
#include <claudepanel/tool_log.h>
#include <claudepanel/context.h>
#include <claudepanel/message_log.h>
#include <claudepanel/usage.h>

#include <ClassEdits.h>

#include <newui/controllers.h>

#include <functional>

#include <atomic>
#include <ctime>
#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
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

namespace CodeToolsVsix
{
    class CppEditor;
}

namespace cpptools
{
    struct IndexedSymbol;
}

namespace codetools
{
    class BuildController;
    class DebuggerController;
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

        ClaudeController(McpController& mcp, ExplorerController& explorer, BuildController& build, DebuggerController& debugger);
        ~ClaudeController() override;

        // Adds the panel (right dock) and the claude.* commands (none of the sending ones MCP-safe: they spend usage).
        void bind(IdeContext& context);
        // After bind().
        ToolbarSpec toolbar();
        // A terminal_run command of the process `pid` ended: the panel lists what it changed, if the call was its Claude's.
        void commandFinished(unsigned long pid, const FolderChanges& changes);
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

        // Sends a prompt with these chips (one context block after it), starting the sidecar and a conversation first
        // when needed. False (with the reason shown) when refused; the chips are then not used up.
        bool ask(const std::string& prompt, const std::vector<claudepanel::Chip>& chips = {});
        bool turnActive() const;   // running, or waiting to start
        void stop();
        void newConversation();
        // The turn is over, however it ended: what Claude wrote last in it, after any tool calls.
        newui::Delegate<ClaudeController, const std::string&> onTurnEnded;

        // C-5: the open folder's conversations are kept in `dir` (its private state); identity: Workspace::identity of
        // the folder, which each file must name. Reopens the newest, shown but not resumed until a prompt is sent.
        void setConversationFolder(const std::filesystem::path& dir, const std::string& identity);
        const claudepanel::StoredConversation& currentConversation() const { return current_; }

        const claudepanel::SidecarHost& host() const { return *host_; }

    protected:
        void beforeDestruction() override;

    private:
        // ---- C-5 conversations ----
        static constexpr std::size_t kSummaryBytes = 6 * 1024;   // "Continue in a new conversation"'s summary chip
        static constexpr std::size_t kMaxCommandFilesNamed = 20; // of the files a command changed
        static constexpr std::size_t kMaxTitleChars = 200;       // a renamed title
        static constexpr const char* kDefaultModel = "Default";
        void showStored(const claudepanel::StoredConversation& conversation);
        void saveConversation();
        void showConversationUsage();
        void showConversationMenu();
        void renameConversation();
        void deleteConversation(const std::string& id);
        // The engine's transcript of `sessionId`, found by the sidecar; then `done(found, path)`.
        // nullopt: it could not be looked up (the sidecar could not start).
        void findTranscript(const std::string& sessionId, std::function<void(std::optional<bool> found, const std::string& path)> done);
        void continueInNew();
        void fillModels();
        void pickModel(std::size_t index);
        std::vector<std::string> models_;   // as the picker shows them: Default first
        claudepanel::ConversationStore store_;
        claudepanel::StoredConversation current_;   // id empty: nothing sent yet, so no file
        bool expired_ = false;                       // the engine no longer has current_.sessionId
        std::string turnText_;                       // onTurnEnded's
        std::string lastTyped_;                      // the prompt as typed, put back when it could not be sent
        bool startSent_ = false;                     // "start" sent, "started" not yet back
        struct Lookup
        {
            std::string requestId;
            std::string sessionId;
            std::function<void(std::optional<bool>, const std::string&)> done;
        };
        std::vector<Lookup> lookups_;   // sent when the sidecar is ready
        int nextRequest_ = 0;
        void sendLookups();

        bool ensureStarted();
        void startConversation();
        void tryAgain();
        // The Problems list's selected problem, or the build's errors, as a prompt with the lines around each.
        void fixProblem();
        void fixBuildErrors();
        void askToFix(const std::string& prompt);

        // Context chips (plan §6). The automatic ones are made when the prompt is sent; a removed one stays off until then.
        static constexpr const char* kDocumentChip = "document";
        static constexpr const char* kProblemsChip = "problems";
        static constexpr const char* kDebugChip = "debug";
        static constexpr int kChipRefreshMs = 700;
        static constexpr std::size_t kMaxConventionsBytes = 16 * 1024;
        static constexpr std::size_t kMaxDeclarationLines = 12;
        static constexpr std::size_t kMaxFileCandidates = 500;
        struct ActiveDocument
        {
            std::wstring path;
            std::string shown;   // relative to the folder when under it
            bool underFolder = false;
            std::size_t caretLine = 0;
            std::optional<claudepanel::ContextChips::Selection> selection;
        };
        std::optional<ActiveDocument> activeDocument() const;
        std::vector<claudepanel::ProblemPrompt::Item> activeProblems(const ActiveDocument& document) const;
        std::string shownPath(const std::filesystem::path& file) const;   // relative when under the folder
        void refreshChips();
        void tickChips();
        void removeChip(const std::string& key);
        void addChip(const std::string& prefix, claudepanel::Chip chip);
        // Every chip for the prompt being sent, the automatic ones made now; the list starts again.
        std::vector<claudepanel::Chip> takeChips();
        void sendTyped(const std::string& text);
        // An entry point that sends at once; during a turn it fills the input box instead and says why.
        void sendNow(const std::string& prompt, std::vector<claudepanel::Chip> chips);
        std::optional<claudepanel::Chip> selectionChip() const;
        void askAboutSelection(const char* prompt);   // null: Ask Claude (fills the input)
        void askAboutDesign(const std::wstring& path, const std::string& selectionText);   // the Designer's Ask Claude
        void askWhy();
        void showEditorMenu(CodeToolsVsix::CppEditor& editor);
        // @-completion
        void onInputChanged(const std::wstring& text, std::size_t caret);
        void pickCompletion(std::size_t index);
        std::optional<claudepanel::Chip> symbolChip(const cpptools::IndexedSymbol& symbol) const;
        // The folder's CLAUDE.md, cut to kMaxConventionsBytes; empty when there is none.
        std::string conventions(bool& cut) const;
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
        std::pair<std::string, bool> shownReadout_;   // the toolbar's text and alarm, as last announced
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
        DebuggerController& debugger_;
        struct HeldChip
        {
            std::string key;
            claudepanel::Chip chip;
        };
        std::vector<HeldChip> heldChips_;   // selections, @file and @symbol chips: kept until sent or removed
        std::set<std::string> removedAuto_;
        std::vector<std::string> shownChipKeys_;
        std::vector<std::string> shownChipLabels_;
        int nextChipId_ = 0;
        struct Completion
        {
            bool file = true;
            std::string path;      // a file: absolute
            std::string usr;       // a symbol
        };
        std::vector<Completion> completions_;
        claudepanel::AtCompletion::Query completionQuery_;
        // The explorer's file search for a word, kept while the next word only adds to it.
        std::string fileSearchWord_;
        std::string fileSearchFolder_;
        std::vector<std::string> fileSearchPaths_;
        bool fileSearchCut_ = false;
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
        static constexpr const char* kExplainPrompt = "Explain what this code does and how it works.";
        static constexpr const char* kFixPrompt =
            "Find what is wrong with this code and fix it with the smallest change that is right. Say in a sentence or two "
            "what was wrong.";
        static constexpr const char* kWhyPrompt =
            "Why did the program stop here? Explain the cause from the stack and the locals, and say how to fix it if the "
            "code is wrong.";
        static constexpr const char* kBusyNote = "A turn is running, so this waits in the input box: press Enter when it ends.";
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

        // The files Claude's tools changed or created in a turn: their exact text (line ends too) before the first change and
        // after the last.
        std::vector<CodeToolsVsix::FileChange> turnEdits_;   // the turn running now
        std::vector<CodeToolsVsix::FileChange> undoable_;    // the last finished turn's, until the next turn starts
        FolderChanges commandChanges_;      // what commands changed in the turn, not listed yet
        std::size_t commandFiles_ = 0;      // those listed, for the turn's row
        void listCommandChanges();
        void noteEdit(const CodeToolsVsix::FileChange& change);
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
