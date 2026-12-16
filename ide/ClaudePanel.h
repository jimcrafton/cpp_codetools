#pragma once

#include <functional>
#include <string>

namespace newui
{
    class Button;
    class Label;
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
        enum class Scheme
        {
            Normal,
            Stopped,
        };

        // body: the loaded claudepanel.newui fragment. Missing views are tolerated (nothing shown for them).
        explicit ClaudePanel(newui::SubView& body);

        std::function<void(const std::string& text)> onSend;   // Enter or Send, with the input's text (trimmed, not empty)
        std::function<void()> onStop;
        std::function<void()> onNewConversation;
        std::function<void()> onTryAgain;   // the banner's button, offered only for a plain limit
        std::function<void()> onShowUsage;

        void appendUser(const std::string& text);
        void appendAssistant(const std::string& delta);   // streamed: a reply's first delta starts its block
        void appendNote(const std::string& line);         // tool rows, errors, refusals: one line, set apart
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
        void appendText(const std::wstring& text);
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
        bool busy_ = false;
        bool inReply_ = false;   // the last thing appended is a reply still streaming
        Scheme scheme_ = Scheme::Normal;
    };
}
