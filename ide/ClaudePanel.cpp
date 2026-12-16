#include "ClaudePanel.h"

#include <newui/controls.h>
#include <newui/keyboard_constants.h>
#include <newui/rootview.h>
#include <newui/subview.h>
#include <newui/utils.h>
#include <newui/viewstyle.h>

namespace codetools
{
    namespace
    {
        void setBackground(newui::SubView* view, const char* role)
        {
            if (view != nullptr)
            {
                view->style().setBackgroundRole(role);
                view->style().markDirty();
            }
        }

        std::wstring trimmed(const std::wstring& text)
        {
            const std::size_t first = text.find_first_not_of(L" \t\r\n");
            if (first == std::wstring::npos)
            {
                return {};
            }
            return text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
        }
    }

    ClaudePanel::ClaudePanel(newui::SubView& body)
    {
        account_ = body.findView<newui::Label>("claudeAccount");
        header_ = body.findView<newui::SubView>("claudeHeader");
        banner_ = body.findView<newui::SubView>("claudeBanner");
        bannerTitle_ = body.findView<newui::Label>("claudeBannerTitle");
        bannerDetail_ = body.findView<newui::Label>("claudeBannerDetail");
        warning_ = body.findView<newui::Label>("claudeWarningLine");
        overage_ = body.findView<newui::Label>("claudeOverageLine");
        conversationArea_ = body.findView<newui::SubView>("claudeConversationArea");
        conversation_ = body.findView<newui::TextControl>("claudeConversation");
        inputArea_ = body.findView<newui::SubView>("claudeInputArea");
        input_ = body.findView<newui::TextControl>("claudeInput");
        send_ = body.findView<newui::Button>("claudeSendButton");
        stop_ = body.findView<newui::Button>("claudeStopButton");
        newConversation_ = body.findView<newui::Button>("claudeNewButton");
        tryAgain_ = body.findView<newui::Button>("claudeTryAgainButton");
        if (tryAgain_ != nullptr)
        {
            tryAgain_->onClick.add([this](newui::Control&) {
                if (onTryAgain)
                {
                    onTryAgain();
                }
                return newui::SyncReturn::Handled;
            });
        }

        for (const char* name : {"claudeConversationScroll", "claudeInputScroll"})
        {
            if (auto* scroll = body.findView<newui::ScrollView>(name))
            {
                scroll->vBar()->useFluentStyle(true);
                scroll->hBar()->useFluentStyle(true);
            }
        }
        if (conversation_ != nullptr)
        {
            conversation_->inputTraits().setReadOnly(true);
        }
        if (input_ != nullptr)
        {
            input_->onReturnPressed.add([this](newui::TextControl&, std::uint32_t keyMask) {
                if ((keyMask & newui::kmShift) != 0)
                {
                    return newui::SyncReturn(newui::SyncReturn::Ignored);   // a newline
                }
                send();
                return newui::SyncReturn(newui::SyncReturn::Handled);
            });
        }
        if (send_ != nullptr)
        {
            send_->onClick.add([this](newui::Control&) {
                send();
                return newui::SyncReturn::Handled;
            });
        }
        if (stop_ != nullptr)
        {
            stop_->onClick.add([this](newui::Control&) {
                if (onStop)
                {
                    onStop();
                }
                return newui::SyncReturn::Handled;
            });
        }
        if (newConversation_ != nullptr)
        {
            newConversation_->onClick.add([this](newui::Control&) {
                if (onNewConversation)
                {
                    onNewConversation();
                }
                return newui::SyncReturn::Handled;
            });
        }
        if (auto* usage = body.findView<newui::Button>("claudeUsageButton"))
        {
            usage->onClick.add([this](newui::Control&) {
                if (onShowUsage)
                {
                    onShowUsage();
                }
                return newui::SyncReturn::Handled;
            });
        }
        updateInput();
    }

    void ClaudePanel::send()
    {
        if (input_ == nullptr || busy_ || scheme_ != Scheme::Normal)
        {
            return;
        }
        const std::wstring text = trimmed(input_->text());
        if (text.empty())
        {
            return;
        }
        input_->setText(L"");
        if (onSend)
        {
            onSend(newui::wideToUtf8(text));
        }
    }

    void ClaudePanel::appendText(const std::wstring& text)
    {
        if (conversation_ == nullptr || text.empty())
        {
            return;
        }
        // Read-only vetoes model edits too (as Output does): lifted for the append.
        conversation_->inputTraits().setReadOnly(false);
        conversation_->model().insert(conversation_->model().length(), text);
        conversation_->inputTraits().setReadOnly(true);
        conversation_->caret().setPosition(newui::text::TextPosition(conversation_->model().length()));
    }

    void ClaudePanel::appendUser(const std::string& text)
    {
        inReply_ = false;
        const bool first = conversation_ == nullptr || conversation_->model().length() == 0;
        appendText((first ? L"" : L"\n") + std::wstring(L"You:\n") + newui::utf8ToWide(text) + L"\n");
    }

    void ClaudePanel::appendAssistant(const std::string& delta)
    {
        if (!inReply_)
        {
            inReply_ = true;
            appendText(L"\nClaude:\n");
        }
        appendText(newui::utf8ToWide(delta));
    }

    void ClaudePanel::appendNote(const std::string& line)
    {
        std::wstring text;
        const std::wstring& now = conversation_ != nullptr ? conversation_->text() : std::wstring();
        if (!now.empty() && now.back() != L'\n')
        {
            text += L'\n';
        }
        text += L"  [" + newui::utf8ToWide(line) + L"]\n";
        appendText(text);
    }

    void ClaudePanel::endReply()
    {
        inReply_ = false;
    }

    void ClaudePanel::clearConversation()
    {
        inReply_ = false;
        if (conversation_ != nullptr)
        {
            conversation_->inputTraits().setReadOnly(false);
            conversation_->model().clear();
            conversation_->inputTraits().setReadOnly(true);
        }
    }

    std::string ClaudePanel::conversationText() const
    {
        return conversation_ != nullptr ? newui::wideToUtf8(conversation_->text()) : std::string();
    }

    void ClaudePanel::setAccount(const std::string& text)
    {
        if (account_ != nullptr)
        {
            account_->setText(text);
        }
    }

    void ClaudePanel::setBusy(bool busy)
    {
        busy_ = busy;
        updateInput();
    }

    void ClaudePanel::setScheme(Scheme scheme, const std::string& bannerTitle, const std::string& bannerDetail,
                                bool canTryAgain)
    {
        if (tryAgain_ != nullptr)
        {
            tryAgain_->setVisible(scheme == Scheme::Stopped && canTryAgain);
        }
        scheme_ = scheme;
        const bool stopped = scheme == Scheme::Stopped;
        setBackground(header_, stopped ? "ErrorBackground" : "TitleBackground");
        setBackground(conversationArea_, stopped ? "ErrorBackground" : "ControlBackground");
        setBackground(inputArea_, stopped ? "ErrorBackground" : "TitleBackground");
        if (account_ != nullptr)
        {
            account_->setTextRole(stopped ? "ErrorText" : "MutedText");
        }
        if (bannerTitle_ != nullptr)
        {
            bannerTitle_->setText(bannerTitle);
        }
        if (bannerDetail_ != nullptr)
        {
            bannerDetail_->setText(bannerDetail);
        }
        if (banner_ != nullptr)
        {
            banner_->setVisible(stopped);
        }
        updateInput();
    }

    void ClaudePanel::setWarning(const std::string& text)
    {
        if (warning_ != nullptr)
        {
            warning_->setText(text);
            warning_->setVisible(!text.empty());
        }
    }

    void ClaudePanel::setOverage(const std::string& text)
    {
        if (overage_ != nullptr)
        {
            overage_->setText(text);
            overage_->setVisible(!text.empty());
        }
    }

    void ClaudePanel::focusInput()
    {
        if (input_ != nullptr && input_->rootView() != nullptr)
        {
            input_->rootView()->setFocusedSubView(input_);
        }
    }

    void ClaudePanel::updateInput()
    {
        const bool open = scheme_ == Scheme::Normal;
        if (input_ != nullptr)
        {
            input_->setEnabled(open);
            input_->inputTraits().setReadOnly(!open);
        }
        if (send_ != nullptr)
        {
            send_->setEnabled(open && !busy_);
        }
        if (stop_ != nullptr)
        {
            stop_->setEnabled(busy_);
        }
    }
}
