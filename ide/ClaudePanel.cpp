#include "ClaudePanel.h"

#include <HighlightController.h>
#include <ThemeEvents.h>

#include <newui/controls.h>
#include <newui/markdown.h>
#include <newui/textstyle.h>
#include <newui/uicolormanager.h>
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

    ClaudePanel::ClaudePanel(newui::SubView& body) : model_(&CodeToolsVsix::highlightStyleName)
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
        body_ = &body;
        approvalCard_ = body.findView<newui::SubView>("claudeApprovalCard");
        approvalTitle_ = body.findView<newui::Label>("claudeApprovalTitle");
        approvalDetail_ = body.findView<newui::Label>("claudeApprovalDetail");
        approvalCount_ = body.findView<newui::Label>("claudeApprovalCount");
        allowConversation_ = body.findView<newui::SubView>("claudeApprovalConversationRow");
        approvalScope_ = body.findView<newui::Label>("claudeApprovalScope");
        alwaysAllow_ = body.findView<newui::Button>("claudeAlwaysAllowButton");
        ideWait_ = body.findView<newui::Label>("claudeIdeWaitLine");
        tokenRow_ = body.findView<newui::SubView>("claudeTokenRow");
        turnRow_ = body.findView<newui::SubView>("claudeTurnRow");
        turnText_ = body.findView<newui::Label>("claudeTurnText");
        continueRow_ = body.findView<newui::SubView>("claudeContinueRow");
        continueText_ = body.findView<newui::Label>("claudeContinueText");
        if (auto* resume = body.findView<newui::Button>("claudeContinueButton"))
        {
            resume->onClick.add([this](newui::Control&) {
                if (onContinue)
                {
                    onContinue();
                }
                return newui::SyncReturn::Handled;
            });
        }
        if (auto* undo = body.findView<newui::Button>("claudeUndoTurnButton"))
        {
            undo->onClick.add([this](newui::Control&) {
                if (onUndoTurn)
                {
                    onUndoTurn();
                }
                return newui::SyncReturn::Handled;
            });
        }
        tokenMeter_ = body.findView<newui::Progress>("claudeTokenMeter");
        tokenText_ = body.findView<newui::Label>("claudeTokenText");
        using Answer = claudepanel::Approvals::Answer;
        for (const auto& [name, answer] : {std::make_pair("claudeAllowOnceButton", Answer::AllowOnce),
                                           std::make_pair("claudeAllowConversationButton", Answer::AllowForConversation),
                                           std::make_pair("claudeAlwaysAllowButton", Answer::AllowAlways),
                                           std::make_pair("claudeDenyButton", Answer::Deny)})
        {
            if (auto* button = body.findView<newui::Button>(name))
            {
                button->onClick.add([this, answer = answer](newui::Control&) {
                    if (!approvalId_.empty() && onApprovalAnswer)
                    {
                        const std::string id = approvalId_;
                        onApprovalAnswer(id, answer);
                    }
                    return newui::SyncReturn::Handled;
                });
            }
        }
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
            // The caret is placed on the press: the release reads where.
            conversation_->onMouseUp.add([this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
                clicked();
                return newui::SyncReturn::Ignored;
            });
            applyStyles();
            themeConnection_ = CodeToolsVsix::ThemeEvents::instance().onChanged.add([this](CodeToolsVsix::ThemeEvents&) {
                applyStyles();
                return newui::SyncReturn::Handled;
            });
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

    ClaudePanel::~ClaudePanel()
    {
        themeConnection_.disconnect();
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

    void ClaudePanel::applyStyles()
    {
        if (conversation_ == nullptr)
        {
            return;
        }
        using Role = newui::UIColorRole;
        const bool dark = newui::UIColorManager::isDarkMode();
        newui::TextStyleSheet* sheet = CodeToolsVsix::highlightStyleSheet(dark ? lex::Theme::dark() : lex::Theme::light()).release();
        auto add = [sheet](const char* name) { return sheet->addStyle(new newui::TextStyle(name)); };
        const newui::Color muted = newui::UIColorManager::colorFor(Role::MutedText);
        const newui::Color link = newui::UIColorManager::colorFor(Role::LinkText);
        const newui::Color codeBack = newui::UIColorManager::colorFor(Role::TitleBackground);   // closest fit for a code panel

        add(newui::Markdown::kBoldStyle)->setBold(true);
        add(newui::Markdown::kItalicStyle)->setItalic(true);
        newui::TextStyle* code = add(newui::Markdown::kCodeStyle);
        code->setFontName(kCodeFont);
        code->setBackgroundColor(codeBack);
        newui::TextStyle* block = add(newui::Markdown::kCodeBlockStyle);
        block->setFontName(kCodeFont);
        block->setLineBackgroundColor(codeBack);
        newui::TextStyle* heading = add(newui::Markdown::kHeadingStyle);
        heading->setBold(true);
        newui::TextStyle* mdLink = add(newui::Markdown::kLinkStyle);
        mdLink->setColor(link);
        mdLink->setUnderline(true);
        newui::TextStyle* quote = add(newui::Markdown::kQuoteStyle);
        quote->setItalic(true);
        quote->setColor(muted);
        add(newui::Markdown::kMarkerStyle)->setColor(muted);

        add(claudepanel::Conversation::kUserHeaderStyle)->setBold(true);
        newui::TextStyle* claude = add(claudepanel::Conversation::kClaudeHeaderStyle);
        claude->setBold(true);
        claude->setColor(link);   // closest fit for an accent
        newui::TextStyle* note = add(claudepanel::Conversation::kNoteStyle);
        note->setItalic(true);
        note->setColor(muted);
        add(claudepanel::Conversation::kToolStyle)->setColor(muted);
        add(claudepanel::Conversation::kToolFailedStyle)->setColor(newui::UIColorManager::colorFor(Role::ErrorText));
        newui::TextStyle* detail = add(claudepanel::Conversation::kToolDetailStyle);
        detail->setFontName(kCodeFont);
        detail->setColor(muted);
        newui::TextStyle* same = add(claudepanel::Conversation::kDiffSameStyle);
        same->setFontName(kCodeFont);
        newui::TextStyle* added = add(claudepanel::Conversation::kDiffAddedStyle);
        added->setFontName(kCodeFont);
        added->setLineBackgroundColor(newui::UIColorManager::colorFor(Role::DiffAddedBackground));
        newui::TextStyle* removed = add(claudepanel::Conversation::kDiffRemovedStyle);
        removed->setFontName(kCodeFont);
        removed->setLineBackgroundColor(newui::UIColorManager::colorFor(Role::DiffRemovedBackground));
        newui::TextStyle* gap = add(claudepanel::Conversation::kDiffGapStyle);
        gap->setItalic(true);
        gap->setColor(muted);
        newui::TextStyle* file = add(claudepanel::Conversation::kFileLinkStyle);
        file->setColor(link);
        file->setUnderline(true);

        conversation_->setStyleSheet(sheet);   // adopted; the last one is freed
    }

    void ClaudePanel::sync(std::size_t from, bool follow)
    {
        if (conversation_ == nullptr)
        {
            return;
        }
        newui::text::TextModel& model = conversation_->model();
        const std::wstring& text = model_.text();
        // Read-only vetoes model edits too (as Output does): lifted for the change.
        conversation_->inputTraits().setReadOnly(false);
        if (from < model.length())
        {
            model.replace(newui::text::TextRange(from, model.length() - from), text.substr(std::min(from, text.size())));
        }
        else if (from < text.size())
        {
            model.insert(model.length(), text.substr(from));
        }
        conversation_->inputTraits().setReadOnly(true);
        conversation_->setStyledRanges(model_.ranges());
        if (follow)
        {
            conversation_->caret().setPosition(newui::text::TextPosition(model.length()));
        }
    }

    void ClaudePanel::clicked()
    {
        if (conversation_ == nullptr || !conversation_->selection().isEmpty())
        {
            return;   // a drag to select, not a click
        }
        const std::size_t offset = conversation_->caret().position().offset();
        const claudepanel::Conversation::Click click = model_.click(offset);
        switch (click.kind)
        {
        case claudepanel::Conversation::Click::Kind::Toggled:
            sync(click.changedFrom, false);
            conversation_->caret().setPosition(newui::text::TextPosition(std::min(offset, conversation_->model().length())));
            break;
        case claudepanel::Conversation::Click::Kind::OpenFile:
            if (onOpenFile)
            {
                onOpenFile(click.target, click.line);
            }
            break;
        case claudepanel::Conversation::Click::Kind::OpenUrl:
            if (onOpenUrl)
            {
                onOpenUrl(click.target);
            }
            break;
        case claudepanel::Conversation::Click::Kind::None:
            break;
        }
    }

    void ClaudePanel::appendUser(const std::string& text)
    {
        sync(model_.addUser(text), true);
    }

    void ClaudePanel::appendAssistant(const std::string& delta)
    {
        sync(model_.appendAssistant(delta), true);
    }

    void ClaudePanel::appendNote(const std::string& line)
    {
        sync(model_.addNote(line), true);
    }

    void ClaudePanel::addFileChange(const std::string& path, const std::wstring& before, const std::wstring& after)
    {
        sync(model_.addFileChange(path, before, after), true);
    }

    void ClaudePanel::toolStarted(const std::string& id, const std::string& name, const std::string& inputJson)
    {
        sync(model_.toolStarted(id, name, inputJson), true);
    }

    void ClaudePanel::toolFinished(const std::string& id, const std::string& result, bool failed, double seconds)
    {
        sync(model_.toolFinished(id, result, failed, seconds), false);
    }

    void ClaudePanel::toolDenied(const std::string& name)
    {
        model_.toolDenied(name);
    }

    void ClaudePanel::endReply()
    {
        model_.endReply();
    }

    void ClaudePanel::clearConversation()
    {
        model_.clear();
        if (conversation_ != nullptr)
        {
            conversation_->inputTraits().setReadOnly(false);
            conversation_->model().clear();
            conversation_->inputTraits().setReadOnly(true);
            conversation_->setStyledRanges({});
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

    void ClaudePanel::showApproval(const claudepanel::Approvals::Request* request, std::size_t waiting)
    {
        approvalId_ = request != nullptr ? request->id : std::string();
        if (approvalCard_ == nullptr)
        {
            return;
        }
        if (request != nullptr)
        {
            if (approvalTitle_ != nullptr)
            {
                approvalTitle_->setText(claudepanel::Approvals::title(*request));
            }
            if (approvalDetail_ != nullptr)
            {
                approvalDetail_->setText(claudepanel::Approvals::detail(*request));
            }
            if (approvalScope_ != nullptr)
            {
                approvalScope_->setText(claudepanel::Approvals::scope(*request));
            }
            if (approvalCount_ != nullptr)
            {
                approvalCount_->setText(waiting > 1 ? "1 of " + std::to_string(waiting) : std::string());
            }
            if (allowConversation_ != nullptr)
            {
                allowConversation_->setVisible(claudepanel::Approvals::offersConversation(*request));
            }
            if (alwaysAllow_ != nullptr)
            {
                alwaysAllow_->setVisible(claudepanel::Approvals::offersAlways(*request));
            }
        }
        approvalCard_->setVisible(request != nullptr);
        body_->updateLayout();
    }

    void ClaudePanel::setTurnChanges(const std::string& text)
    {
        if (turnRow_ == nullptr)
        {
            return;
        }
        if (turnText_ != nullptr)
        {
            turnText_->setText(text);
        }
        turnRow_->setVisible(!text.empty());
        body_->updateLayout();
    }

    void ClaudePanel::setContinueOffer(const std::string& text)
    {
        if (continueRow_ == nullptr)
        {
            return;
        }
        if (continueText_ != nullptr)
        {
            continueText_->setText(text);
        }
        continueRow_->setVisible(!text.empty());
        body_->updateLayout();
    }

    std::string ClaudePanel::tokenText(std::int64_t tokens, std::int64_t max)
    {
        const auto shortly = [](std::int64_t n) {
            return n < 1000 ? std::to_string(n) : std::to_string((n + 500) / 1000) + "k";
        };
        const std::int64_t percent = max > 0 ? (tokens * 100 + max / 2) / max : 0;
        return shortly(tokens) + " / " + shortly(max) + " tokens (" + std::to_string(percent) + "%)";
    }

    void ClaudePanel::setContextUse(std::int64_t tokens, std::int64_t max)
    {
        if (tokenRow_ == nullptr)
        {
            return;
        }
        if (max > 0)
        {
            const float used = static_cast<float>(tokens) / static_cast<float>(max);
            if (tokenMeter_ != nullptr)
            {
                tokenMeter_->setValue(used);
                using Fill = newui::ThemedProgressBarFillStyle::FillState;
                tokenMeter_->setFillState(used >= kFull ? Fill::Error : used >= kNearFull ? Fill::Paused : Fill::Normal);
            }
            if (tokenText_ != nullptr)
            {
                tokenText_->setText(tokenText(tokens, max));
            }
        }
        tokenRow_->setVisible(max > 0);
        body_->updateLayout();
    }

    void ClaudePanel::setIdeWaiting(const std::string& question)
    {
        if (ideWait_ == nullptr)
        {
            return;
        }
        ideWait_->setText(question.empty() ? std::string() : "Waiting for your answer in the IDE's bar: " + question);
        ideWait_->setVisible(!question.empty());
        body_->updateLayout();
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
