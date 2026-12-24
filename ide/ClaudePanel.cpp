#include "ClaudePanel.h"

#include <HighlightController.h>
#include <Settings.h>
#include <ThemeEvents.h>

#include <newui/controls.h>
#include <newui/markdown.h>
#include <newui/textstyle.h>
#include <newui/uicolormanager.h>
#include <newui/bundle.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/models.h>
#include <newui/runloop.h>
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
        conversations_ = body.findView<newui::Button>("claudeConversationsButton");
        if (conversations_ != nullptr)
        {
            conversations_->onClick.add([this](newui::Control&) {
                if (onShowConversations)
                {
                    newui::RunLoop::current().post(this, [this]() { onShowConversations(); });   // after the click is done
                }
                return newui::SyncReturn::Handled;
            });
        }
        modelPicker_ = body.findView<newui::DropDownList>("claudeModel");
        if (modelPicker_ != nullptr)
        {
            modelPicker_->onSelectionChanged.add([this](newui::DropDownList& list) {
                if (!fillingModels_ && list.selectedIndex() && onModelPicked)
                {
                    onModelPicked(*list.selectedIndex());
                }
                return newui::SyncReturn::Handled;
            });
        }
        conversationUsage_ = body.findView<newui::Label>("claudeConversationUsage");
        expiredRow_ = body.findView<newui::SubView>("claudeExpiredRow");
        expiredText_ = body.findView<newui::Label>("claudeExpiredText");
        if (auto* continueNew = body.findView<newui::Button>("claudeContinueNewButton"))
        {
            continueNew->onClick.add([this](newui::Control&) {
                if (onContinueInNew)
                {
                    newui::RunLoop::current().post(this, [this]() { onContinueInNew(); });
                }
                return newui::SyncReturn::Handled;
            });
        }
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
        undoTurn_ = body.findView<newui::Button>("claudeUndoTurnButton");
        if (undoTurn_ != nullptr)
        {
            undoTurn_->onClick.add([this](newui::Control&) {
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
            // Several appearance keys change at once when the Options dialog applies: restyle once, after them.
            settingsConnection_ = CodeToolsVsix::Settings::instance().onChanged.add([this](CodeToolsVsix::Settings&, std::string key) {
                if (key.rfind(CodeToolsVsix::EditorAppearance::kKeyPrefix, 0) == 0 && !stylesPosted_ && newui::RunLoop::current())
                {
                    stylesPosted_ = true;
                    newui::RunLoop::current().post(this, [this]() {
                        stylesPosted_ = false;
                        applyStyles();
                    });
                }
                return newui::SyncReturn::Ignored;
            });
        }
        chips_ = body.findView<newui::SubView>("claudeChips");
        atList_ = body.findView<newui::ListView>("claudeAtList");
        inputNote_ = body.findView<newui::Label>("claudeInputNote");
        if (atList_ != nullptr)
        {
            atList_->setModel(new newui::StringListModel());   // adopted
            atList_->setRowHeight(kCompletionRowHeight);
            atList_->onSelectionChanged.add([this](newui::ListView&) {
                if (!movingCompletion_)
                {
                    pickCompletion();   // a click
                }
                return newui::SyncReturn::Handled;
            });
        }
        if (input_ != nullptr)
        {
            input_->onKeyDownFirst.add([this](newui::TextControl&, std::uint32_t, std::uint32_t key) {
                if (completionCount_ == 0)
                {
                    return newui::SyncReturn(newui::SyncReturn::Ignored);
                }
                if (key == newui::vkUpArrow || key == newui::vkDownArrow)
                {
                    moveCompletion(key == newui::vkUpArrow ? -1 : 1);
                }
                else if (key == newui::vkReturn || key == newui::vkTab)
                {
                    pickCompletion();
                }
                else if (key == newui::vkEscape)
                {
                    showCompletions({});
                }
                else
                {
                    return newui::SyncReturn(newui::SyncReturn::Ignored);
                }
                return newui::SyncReturn(newui::SyncReturn::Handled);
            });
            // Coalesced, after the caret has moved with the text.
            auto changed = [this]() {
                if (inputChangePosted_)
                {
                    return;
                }
                inputChangePosted_ = true;
                newui::RunLoop::current().post(this, [this]() {
                    inputChangePosted_ = false;
                    if (onInputChanged && input_ != nullptr)
                    {
                        const newui::text::TextPosition at = input_->caret().position();
                        onInputChanged(newui::toWideString(input_->text()), at.isValid() ? at.offset() : input_->text().size());
                    }
                });
            };
            input_->model().onChanged.add([changed](newui::Model&) {
                changed();
                return newui::SyncReturn::Handled;
            });
            input_->caret().onPositionChanged.add([changed](newui::text::Caret&) {
                changed();
                return newui::SyncReturn::Handled;
            });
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
        settingsConnection_.disconnect();
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void ClaudePanel::setInputText(const std::string& text)
    {
        if (input_ == nullptr)
        {
            return;
        }
        input_->setText(newui::utf8ToUtf16(text));
        input_->caret().setPosition(newui::text::TextPosition(input_->text().size()));
        focusInput();
    }

    void ClaudePanel::setInputNote(const std::string& text)
    {
        if (inputNote_ == nullptr)
        {
            return;
        }
        inputNote_->setText(text);
        inputNote_->setVisible(!text.empty());
        fitInputArea();
    }

    void ClaudePanel::setChips(const std::vector<ChipRow>& chips)
    {
        if (chips_ == nullptr)
        {
            return;
        }
        const std::vector<newui::SubView*> old = chips_->childViews();   // copied: removeChild changes it
        for (newui::SubView* child : old)
        {
            chips_->removeChild(child);
            delete child;
        }
        chipCount_ = 0;
        for (const ChipRow& chip : chips)
        {
            newui::View* loaded = newui::Bundle::instance().loadView("claudechip");
            auto* row = dynamic_cast<newui::SubView*>(loaded);
            auto* label = row != nullptr ? row->findView<newui::Label>("claudeChip") : nullptr;
            auto* remove = row != nullptr ? row->findView<newui::Button>("claudeChipRemove") : nullptr;
            if (label == nullptr || remove == nullptr)
            {
                if (loaded != nullptr)
                {
                    loaded->destroy();
                    delete loaded;
                }
                continue;
            }
            row->setName("claudeChipRow." + chip.key);
            label->setName("claudeChip." + chip.key);
            label->setText(chip.label);
            remove->setName("claudeChipRemove." + chip.key);
            const std::string key = chip.key;
            remove->onClick.add([this, key](newui::Control&) {
                // Not here: the handler's own row goes.
                newui::RunLoop::current().post(this, [this, key]() {
                    if (onRemoveChip)
                    {
                        onRemoveChip(key);
                    }
                });
                return newui::SyncReturn::Handled;
            });
            chips_->addChild(row);
            ++chipCount_;
        }
        chips_->setVisible(chipCount_ > 0);
        fitInputArea();
    }

    void ClaudePanel::appendContext(const std::string& summary, const std::string& text)
    {
        sync(model_.addContext(summary, text), true);
    }

    void ClaudePanel::showCompletions(const std::vector<std::string>& items)
    {
        if (atList_ == nullptr)
        {
            return;
        }
        auto* model = dynamic_cast<newui::StringListModel*>(atList_->model());
        if (model == nullptr)
        {
            return;
        }
        movingCompletion_ = true;
        model->clear();
        for (const std::string& item : items)
        {
            model->addItem(item);
        }
        completionCount_ = items.size();
        atList_->setSelectedIndex(items.empty() ? std::nullopt : std::optional<std::size_t>(0));
        movingCompletion_ = false;
        atList_->setVisible(!items.empty());
        fitInputArea();
    }

    void ClaudePanel::moveCompletion(int by)
    {
        if (atList_ == nullptr || completionCount_ == 0)
        {
            return;
        }
        const std::size_t now = atList_->selectedIndex().value_or(0);
        const std::size_t next = by < 0 ? (now == 0 ? completionCount_ - 1 : now - 1) : (now + 1) % completionCount_;
        movingCompletion_ = true;
        atList_->setSelectedIndex(next);
        movingCompletion_ = false;
    }

    void ClaudePanel::pickCompletion()
    {
        if (atList_ == nullptr || completionCount_ == 0)
        {
            return;
        }
        const std::size_t index = atList_->selectedIndex().value_or(0);
        showCompletions({});
        if (onCompletionPicked)
        {
            onCompletionPicked(index);
        }
        focusInput();
    }

    void ClaudePanel::replaceInput(std::size_t start, std::size_t length, const std::wstring& with)
    {
        if (input_ == nullptr)
        {
            return;
        }
        std::wstring text = newui::toWideString(input_->text());
        if (start > text.size())
        {
            return;
        }
        text.replace(start, (std::min)(length, text.size() - start), with);
        input_->setText(newui::fromWide(text));
        input_->caret().setPosition(newui::text::TextPosition(start + with.size()));
    }

    void ClaudePanel::fitInputArea()
    {
        if (inputArea_ == nullptr)
        {
            return;
        }
        float extra = 0.0f;
        if (chips_ != nullptr)
        {
            const float chipsHeight = chipCount_ == 0 ? 0.0f : chipCount_ * kChipHeight + (chipCount_ - 1) * kChipSpacing;
            chips_->setDesiredSize(newui::Size(0.0f, chipsHeight));
            extra += chipCount_ == 0 ? 0.0f : chipsHeight + kChipSpacing * 2;
        }
        if (atList_ != nullptr)
        {
            const float listHeight = (std::min)(completionCount_, kCompletionRowsShown) * kCompletionRowHeight + 4.0f;
            atList_->setDesiredSize(newui::Size(0.0f, completionCount_ == 0 ? 0.0f : listHeight));
            extra += completionCount_ == 0 ? 0.0f : listHeight + kChipSpacing * 2;
        }
        if (inputNote_ != nullptr && inputNote_->isVisible())
        {
            extra += kInputNoteHeight;
        }
        inputArea_->setDesiredSize(newui::Size(0.0f, kInputAreaHeight + extra));
        body_->updateLayout();
        inputArea_->updateLayout();
    }

    void ClaudePanel::send()
    {
        if (input_ == nullptr || busy_ || scheme_ != Scheme::Normal)
        {
            return;
        }
        const std::wstring text = trimmed(newui::toWideString(input_->text()));
        if (text.empty())
        {
            return;
        }
        input_->setText(u"");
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
        using Item = CodeToolsVsix::EditorAppearance::Item;
        const bool dark = newui::UIColorManager::isDarkMode();
        // Code blocks mix languages, so they take Fonts and Colors' All languages look (its font family, not its size).
        const CodeToolsVsix::EditorAppearance::Resolved look =
            CodeToolsVsix::EditorAppearance::fromSettings(CodeToolsVsix::Settings::instance()).resolved(CodeToolsVsix::EditorAppearance::kAll, dark);
        newui::TextStyleSheet* sheet = CodeToolsVsix::highlightStyleSheet(look).release();
        auto add = [sheet](const char* name) { return sheet->addStyle(new newui::TextStyle(name)); };
        const newui::Color muted = newui::UIColorManager::colorFor(Role::MutedText);
        const newui::Color link = newui::UIColorManager::colorFor(Role::LinkText);
        const auto part = [&look](Item item, const newui::Color& otherwise) {
            const auto it = look.parts.find(item);
            return it == look.parts.end() ? otherwise : CodeToolsVsix::colorFromArgb(it->second.color);
        };
        const newui::Color codeBack = part(Item::Background, newui::UIColorManager::colorFor(Role::TitleBackground));   // closest fit for a code panel
        const newui::Color codeText = part(Item::Text, newui::Color::null());
        const std::string codeFont = look.family.empty() ? std::string(kCodeFont) : look.family;

        add(newui::Markdown::kBoldStyle)->setBold(true);
        add(newui::Markdown::kItalicStyle)->setItalic(true);
        newui::TextStyle* code = add(newui::Markdown::kCodeStyle);
        code->setFontName(codeFont);
        code->setBackgroundColor(codeBack);
        code->setColor(codeText);
        newui::TextStyle* block = add(newui::Markdown::kCodeBlockStyle);
        block->setFontName(codeFont);
        block->setLineBackgroundColor(codeBack);
        block->setColor(codeText);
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
        detail->setFontName(codeFont);
        detail->setColor(muted);
        newui::TextStyle* same = add(claudepanel::Conversation::kDiffSameStyle);
        same->setFontName(codeFont);
        newui::TextStyle* added = add(claudepanel::Conversation::kDiffAddedStyle);
        added->setFontName(codeFont);
        added->setLineBackgroundColor(newui::UIColorManager::colorFor(Role::DiffAddedBackground));
        newui::TextStyle* removed = add(claudepanel::Conversation::kDiffRemovedStyle);
        removed->setFontName(codeFont);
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
            model.replace(newui::text::TextRange(from, model.length() - from), newui::fromWide(text.substr(std::min(from, text.size()))));
        }
        else if (from < text.size())
        {
            model.insert(model.length(), newui::fromWide(text.substr(from)));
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

    void ClaudePanel::setConversationTitle(const std::string& title)
    {
        if (conversations_ != nullptr)
        {
            conversations_->setText((title.empty() ? std::string("New conversation") : title) + "  v");
        }
    }

    newui::View* ClaudePanel::conversationsButton() const
    {
        return conversations_;
    }

    void ClaudePanel::setModels(const std::vector<std::string>& models, std::size_t selected)
    {
        if (modelPicker_ == nullptr)
        {
            return;
        }
        fillingModels_ = true;
        auto* list = new newui::StringListModel();
        for (const std::string& model : models)
        {
            list->addItem(model);
        }
        modelPicker_->setModel(list);   // adopted
        modelPicker_->setSelectedIndex(selected < models.size() ? std::optional<std::size_t>(selected) : std::nullopt);
        fillingModels_ = false;
    }

    void ClaudePanel::setConversationUsage(const std::string& text)
    {
        if (conversationUsage_ != nullptr)
        {
            conversationUsage_->setText(text);
        }
    }

    void ClaudePanel::setExpired(const std::string& text)
    {
        if (expiredRow_ == nullptr)
        {
            return;
        }
        if (expiredText_ != nullptr)
        {
            expiredText_->setText(text);
        }
        expiredRow_->setVisible(!text.empty());
        body_->updateLayout();
    }

    bool ClaudePanel::showConversationJson(const std::string& json)
    {
        claudepanel::Conversation restored;
        if (!restored.fromJson(json))
        {
            return false;
        }
        clearConversation();
        model_.fromJson(json);
        sync(0, true);
        return true;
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
        return conversation_ != nullptr ? newui::utf16ToUtf8(conversation_->text()) : std::string();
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

    void ClaudePanel::setTurnChanges(const std::string& text, bool canUndo)
    {
        if (turnRow_ == nullptr)
        {
            return;
        }
        if (turnText_ != nullptr)
        {
            turnText_->setText(text);
        }
        if (undoTurn_ != nullptr)
        {
            undoTurn_->setVisible(canUndo);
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
