#include "DiffView.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <stdexcept>

namespace codetools
{
    template <typename T>
    T* DiffView::need(const char* name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("DiffView: gitdiff.newui has no view named \"") + name + "\"");
        }
        return view;
    }

    DiffView::DiffView()
    {
        setName("gitDiffView");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("gitdiff"));
        if (content == nullptr)
        {
            throw std::runtime_error("DiffView: gitdiff.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        title_ = need<newui::Label>("gitDiffTitle");
        stage_ = need<newui::Button>("gitDiffStage");
        previous_ = need<newui::Button>("gitDiffPrevious");
        next_ = need<newui::Button>("gitDiffNext");
        scroll_ = need<newui::ScrollView>("gitDiffScroll");
        text_ = need<newui::TextControl>("gitDiffText");
        text_->setFont(newui::FontManager::monospaceFont(13.0f));
        text_->setWordWrap(false);
        text_->controller().inputTraits().setReadOnly(true);
        connect(stage_->onClick, [this](newui::Control&) {
            onStage(*this);
            return newui::SyncReturn::Handled;
        });
        connect(previous_->onClick, [this](newui::Control&) {
            step(-1);
            return newui::SyncReturn::Handled;
        });
        connect(next_->onClick, [this](newui::Control&) {
            step(1);
            return newui::SyncReturn::Handled;
        });
        connect(need<newui::Button>("gitDiffOpen")->onClick, [this](newui::Control&) {
            onOpen(*this, openLine());
            return newui::SyncReturn::Handled;
        });
        connect(newui::UIColorManager::instance().onThemeChanged, [this](newui::UIColorManager&) {
            applyColors();
            return newui::SyncReturn::Ignored;
        });
    }

    void DiffView::setSource(const std::string& relative, DiffKind kind)
    {
        relative_ = relative;
        kind_ = kind;
        stage_->setText(kind == DiffKind::Staged ? "Unstage Change" : "Stage Change");
        stage_->setVisible(kind != DiffKind::Committed && kind != DiffKind::Compared);
    }

    void DiffView::setCompared(const std::string& relative, DiffPair pair)
    {
        setSource(relative, DiffKind::Compared);
        pair_ = std::move(pair);
    }

    void DiffView::setDiff(DiffText diff, const std::string& note)
    {
        const std::string sides = kind_ == DiffKind::Compared ? pair_.title : kind_ == DiffKind::Committed ? "last commit and now" : kind_ == DiffKind::Staged ? "last commit and staged" : "staged and now";
        const std::string count = diff.changes.empty() ? note : std::to_string(diff.changes.size()) + (diff.changes.size() == 1 ? " change" : " changes");
        title_->setText(relative_ + ": " + sides + "   " + count);
        for (newui::Button* button : { stage_, previous_, next_ })
        {
            button->setEnabled(!diff.changes.empty());
        }
        if (filled_ && diff.text == diff_.text)
        {
            return;
        }
        const std::size_t at = filled_ ? currentChange() : 0;
        filled_ = true;
        diff_ = std::move(diff);
        text_->setLineAnnotations({});
        text_->setDecorations({});
        text_->controller().inputTraits().setReadOnly(false);
        text_->setText(newui::fromWide(diff_.text));
        text_->controller().inputTraits().setReadOnly(true);
        applyColors();
        if (!diff_.changes.empty())
        {
            goTo(at < diff_.changes.size() ? at : diff_.changes.size() - 1);
        }
    }

    void DiffView::applyColors()
    {
        diff_.color();
        text_->setLineAnnotations(diff_.tints);
        text_->setDecorations(diff_.words);
    }

    std::size_t DiffView::currentChange() const
    {
        return diff_.changeAt(text_->caret().position().offset());
    }

    std::size_t DiffView::openLine() const
    {
        return diff_.rows.empty() ? 1 : diff_.rows[diff_.rowAt(text_->caret().position().offset())].newLine;
    }

    void DiffView::step(int direction)
    {
        const std::size_t count = diff_.changes.size();
        if (count == 0)
        {
            return;
        }
        const std::size_t at = currentChange();
        // From a line above a change, next is that one.
        const std::size_t row = diff_.rowAt(text_->caret().position().offset());
        const bool inside = diff_.rows[row].change == at && diff_.rows[row].kind != DiffText::RowKind::Heading;
        goTo(direction > 0 ? (inside ? (at + 1) % count : at) : (at + count - 1) % count);
    }

    void DiffView::goTo(std::size_t change)
    {
        const std::size_t offset = diff_.offsetOf(change);
        text_->selection().clear();
        text_->caret().setPosition(newui::text::TextPosition(offset));
        newui::TextController& controller = text_->controller();
        controller.ensureLayoutUpToDate();
        const newui::text::TextLayoutEngine& layout = controller.layoutEngine();
        const float top = layout.lineTop(layout.lineAt(offset)) - controller.textArea().height() / 3.0f;
        scroll_->vBar()->setValue(top > 0.0f ? top : 0.0f);
        text_->keepScrollPosition();
    }

    std::wstring DiffView::text() const
    {
        return diff_.text;
    }

    void DiffView::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        static constexpr const char* kKinds[] = { "heading", "same", "removed", "added" };
        for (std::size_t i = 0; i < diff_.rows.size(); ++i)
        {
            const DiffText::Row& row = diff_.rows[i];
            const std::size_t end = i + 1 < diff_.rows.size() ? diff_.rows[i + 1].offset : diff_.text.size();
            newui::AutomationItem item;
            item.kind = kKinds[static_cast<std::size_t>(row.kind)];
            item.text = newui::wideToUtf8(diff_.text.substr(row.offset, end - row.offset - 1));
            for (const newui::text::TextDecoration& word : diff_.words)
            {
                if (word.start >= row.offset && word.start < end)
                {
                    item.detail += (item.detail.empty() ? "" : "|") + newui::wideToUtf8(diff_.text.substr(word.start, word.length));
                }
            }
            out.push_back(std::move(item));
        }
    }

    DiffEditor::DiffEditor(HWND parent)
    {
        constexpr float kInitialSize = 100.0f;
        auto root = std::make_unique<newui::RootView>(parent, CodeToolsVsix::NativeEditManager::moduleHandle(),
                                                      newui::Rect(0.0f, 0.0f, kInitialSize, kInitialSize), "gitDiffRoot");
        root->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* view = new DiffView();
        view->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        root->addChild(view);
        if (!root->initialize())
        {
            return;   // no RootView: windowHandle() reports the failure
        }
        setRootView(std::move(root));
    }

    DiffView* DiffEditor::view() const
    {
        newui::RootView* root = getRootView();
        return root != nullptr ? dynamic_cast<DiffView*>(root->findView("gitDiffView")) : nullptr;
    }

    bool DiffEditor::load(const wchar_t*, std::size_t)
    {
        return false;
    }

    bool DiffEditor::save(const wchar_t*, std::size_t)
    {
        return false;
    }

    bool DiffEditor::execCommand(EditorCommand command, std::uint32_t, const EditorCommandArgs*)
    {
        newui::TextControl* text = view() != nullptr ? view()->findView<newui::TextControl>("gitDiffText") : nullptr;
        if (text == nullptr || command != EditorCommand::Copy)
        {
            return false;
        }
        text->copy();
        return true;
    }

    bool DiffEditor::documentText(std::wstring& out) const
    {
        const DiffView* shown = view();
        out = shown != nullptr ? shown->text() : std::wstring();
        return shown != nullptr;
    }
}
