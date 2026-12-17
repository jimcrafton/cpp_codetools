#pragma once

#include <claudepanel/approvals.h>
#include <claudepanel/conversation.h>
#include <newui/delegate.h>

#include <functional>
#include <string>

namespace newui
{
    class Button;
    class Label;
    class Progress;
    class SubView;
    class TextControl;
}

namespace codetools
{
    // The Claude panel's views (Resources/claudepanel.newui): the conversation, the input, the banner and the limit
    // scheme (docs/ide-claude-panel-plan.md §3, §5a). Only looks and input; ClaudeController decides what to show.
    class ClaudePanel
    {
    public:
        // Stopped: a limit, a refused paid-usage offer or pay-as-you-go usage. The panel switches to the Error roles
        // and the input is disabled until the scheme goes back to Normal.
        static constexpr const char* kCodeFont = "Cascadia Mono";

        enum class Scheme
        {
            Normal,
            Stopped,
        };

        // body: the loaded claudepanel.newui fragment. Missing views are tolerated (nothing shown for them).
        explicit ClaudePanel(newui::SubView& body);
        ~ClaudePanel();
        ClaudePanel(const ClaudePanel&) = delete;
        ClaudePanel& operator=(const ClaudePanel&) = delete;

        std::function<void(const std::string& text)> onSend;   // Enter or Send, with the input's text (trimmed, not empty)
        std::function<void()> onStop;
        std::function<void()> onNewConversation;
        std::function<void()> onTryAgain;   // the banner's button, offered only for a plain limit
        std::function<void()> onShowUsage;
        std::function<void(const std::string& path, int line)> onOpenFile;   // a tool row's file name (line 0: none)
        std::function<void(const std::string& url)> onOpenUrl;               // a link in a reply
        std::function<void(const std::string& requestId, claudepanel::Approvals::Answer answer)> onApprovalAnswer;

        // The approval card (§5) for `request`, or none. waiting: how many questions there are, this one included.
        void showApproval(const claudepanel::Approvals::Request* request, std::size_t waiting);
        // "Changed 2 files: a.cpp, b.h" with an Undo button; empty hides the row.
        void setTurnChanges(const std::string& text);
        std::function<void()> onUndoTurn;
        // A turn stopped at the step limit: why, with a Continue button; empty hides it.
        void setContinueOffer(const std::string& text);
        std::function<void()> onContinue;

        // How full the context is (the engine's last report); max 0 hides the meter.
        void setContextUse(std::int64_t tokens, std::int64_t max);
        static std::string tokenText(std::int64_t tokens, std::int64_t max);   // "41k / 200k tokens (21%)"
        static constexpr float kNearFull = 0.75f;   // the meter turns to its warning colour
        static constexpr float kFull = 0.9f;        // and to its error colour

        // The IDE's own bar is asking about one of Claude's calls; empty hides the line.
        void setIdeWaiting(const std::string& question);

        // The conversation's own styles (claudepanel::Conversation, newui::Markdown) and the code colours. Again on a
        // theme change.
        void applyStyles();

        void appendUser(const std::string& text);
        void appendAssistant(const std::string& delta);   // streamed: a reply's first delta starts its block
        void appendNote(const std::string& line);         // errors, refusals: one line, set apart
        void addFileChange(const std::string& path, const std::wstring& before, const std::wstring& after);
        // A tool row, collapsed: "Read Foo.cpp ...". inputJson: the tool's input as JSON text.
        void toolStarted(const std::string& id, const std::string& name, const std::string& inputJson);
        void toolFinished(const std::string& id, const std::string& result, bool failed, double seconds);
        void toolDenied(const std::string& name);
        void endReply();                                  // the turn ended: the next text starts a new block
        void clearConversation();
        std::string conversationText() const;

        void setAccount(const std::string& text);
        // A turn is running: Send is off and Stop is on.
        void setBusy(bool busy);
        bool busy() const { return busy_; }

        void setScheme(Scheme scheme, const std::string& bannerTitle = {}, const std::string& bannerDetail = {},
                       bool canTryAgain = false);
        Scheme scheme() const { return scheme_; }
        // Empty hides the line.
        void setWarning(const std::string& text);
        void setOverage(const std::string& text);

        void focusInput();

    private:
        void send();
        // Shows the model's text from `from` on, and its ranges. follow: keep the end in view.
        void sync(std::size_t from, bool follow);
        void clicked();
        void updateInput();

        newui::Label* account_ = nullptr;
        newui::SubView* header_ = nullptr;
        newui::SubView* banner_ = nullptr;
        newui::Label* bannerTitle_ = nullptr;
        newui::Label* bannerDetail_ = nullptr;
        newui::Label* warning_ = nullptr;
        newui::Label* overage_ = nullptr;
        newui::SubView* conversationArea_ = nullptr;
        newui::TextControl* conversation_ = nullptr;
        newui::SubView* inputArea_ = nullptr;
        newui::TextControl* input_ = nullptr;
        newui::Button* send_ = nullptr;
        newui::Button* stop_ = nullptr;
        newui::Button* newConversation_ = nullptr;
        newui::Button* tryAgain_ = nullptr;
        newui::SubView* body_ = nullptr;
        newui::SubView* approvalCard_ = nullptr;
        newui::Label* approvalTitle_ = nullptr;
        newui::Label* approvalDetail_ = nullptr;
        newui::Label* approvalCount_ = nullptr;
        newui::SubView* allowConversation_ = nullptr;   // the row with "Allow for this conversation"
        newui::Label* approvalScope_ = nullptr;
        newui::Button* alwaysAllow_ = nullptr;
        newui::Label* ideWait_ = nullptr;
        newui::SubView* tokenRow_ = nullptr;
        newui::SubView* turnRow_ = nullptr;
        newui::Label* turnText_ = nullptr;
        newui::SubView* continueRow_ = nullptr;
        newui::Label* continueText_ = nullptr;
        newui::Progress* tokenMeter_ = nullptr;
        newui::Label* tokenText_ = nullptr;
        std::string approvalId_;   // the card's request
        bool busy_ = false;
        claudepanel::Conversation model_;
        newui::Connection themeConnection_;
        Scheme scheme_ = Scheme::Normal;
    };
}
