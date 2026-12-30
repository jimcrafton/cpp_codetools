#include "DiffView.h"

#include <EditorAppearance.h>
#include <HighlightController.h>
#include <MinimapStrip.h>
#include <Settings.h>

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/segmentedcontrol.h>
#include <newui/textfolding.h>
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
        layout_ = need<newui::SegmentedControl>("gitDiffLayout");
        revert_ = need<newui::Button>("gitDiffRevert");
        for (std::size_t i = 0; i < kChoices; ++i)
        {
            choices_[i] = need<newui::Button>(("gitDiffChoice" + std::to_string(i + 1)).c_str());
            connect(choices_[i]->onClick, [this, i](newui::Control&) {
                onChoice(*this, i);
                return newui::SyncReturn::Handled;
            });
        }
        strip_ = new CodeToolsVsix::MinimapStrip();
        strip_->setName("gitDiffStrip");
        strip_->setVisible(true);
        strip_->setDesiredSize(newui::Size(kStripWidth, 0.0f));
        need<newui::SubView>("gitDiffBody")->addChild(strip_);
        connect(strip_->onLineClicked, [this](CodeToolsVsix::MinimapStrip&, std::size_t row) {
            if (row < panes_[used_].diff->rows.size())
            {
                goTo(panes_[used_].diff->changeFrom(row));
            }
            return newui::SyncReturn::Handled;
        });
        hook(kUnified, "gitDiffScroll", "gitDiffText", diff_.unified);
        hook(kOld, "gitDiffOldScroll", "gitDiffOld", diff_.before);
        hook(kNew, "gitDiffNewScroll", "gitDiffNew", diff_.after);
        for (const auto& [from, to] : { std::pair<std::size_t, std::size_t>(kOld, kNew), std::pair<std::size_t, std::size_t>(kNew, kOld) })
        {
            connect(panes_[from].scroll->vBar()->onValueChanged, [this, from = from, to = to](newui::ScrollBar&) {
                follow(panes_[from], panes_[to]);
                return newui::SyncReturn::Ignored;
            });
        }
        using CodeToolsVsix::Settings;
        layout_->setSelectedIndex(Settings::instance().getString(Settings::kDiffLayout) == L"side by side" ? 1 : 0);
        showLayout();
        connect(layout_->onSelectionChanged, [this](newui::SegmentedControl&) {
            showLayout();
            if (!settingLayout_)
            {
                onLayoutChosen(*this);
            }
            return newui::SyncReturn::Handled;
        });
        connect(revert_->onClick, [this](newui::Control&) {
            onRevert(*this);
            return newui::SyncReturn::Handled;
        });
        connect(CodeToolsVsix::Settings::instance().onChanged, [this](CodeToolsVsix::Settings&, const std::string& key) {
            if (key.rfind(CodeToolsVsix::EditorAppearance::kKeyPrefix, 0) == 0 && !lookPending_)
            {
                lookPending_ = true;
                newui::RunLoop::current().post(this, [this]() { applyLook(); });
            }
            return newui::SyncReturn::Ignored;
        });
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
            applyLook();
            return newui::SyncReturn::Ignored;
        });
    }

    void DiffView::hook(std::size_t index, const char* scroll, const char* text, const DiffText& diff)
    {
        Pane& pane = panes_[index];
        pane = { need<newui::ScrollView>(scroll), need<newui::TextFoldingControl>(text), &diff };
        pane.text->setWordWrap(false);
        pane.text->controller().inputTraits().setReadOnly(true);
        pane.text->foldingController()->setChangeLaneVisible(true);
        connect(pane.text->controller().onEditStateChanged, [this, index](newui::TextController&) {
            useCaret(index);
            return newui::SyncReturn::Ignored;
        });
        connect(pane.text->onGotFocus, [this, index](newui::View&) {
            useCaret(index);
            return newui::SyncReturn::Ignored;
        });
        connect(pane.text->controller().onCopying, [&diff](newui::TextController&, const newui::text::TextRange& range, std::u16string& copied) {
            copied = newui::fromWide(diff.codeIn(range.start(), range.length()));
            return newui::SyncReturn::Handled;
        });
    }

    bool DiffView::sideBySide() const
    {
        return layout_->selectedIndex() == 1;
    }

    void DiffView::copy()
    {
        panes_[used_].text->copy();
    }

    void DiffView::showLayout()
    {
        const std::size_t change = currentChange();
        used_ = sideBySide() ? kNew : kUnified;
        row_ = 0;
        panes_[kUnified].scroll->setVisible(!sideBySide());
        need<newui::SubView>("gitDiffSides")->setVisible(sideBySide());
        need<newui::SubView>("gitDiffBody")->updateLayout();
        fill();
        if (change != DiffText::kNoChange)
        {
            goTo(change);
        }
    }

    void DiffView::fill()
    {
        filling_ = true;
        for (Pane& pane : panes_)
        {
            if ((&pane != &panes_[kUnified]) != sideBySide())
            {
                continue;
            }
            auto& traits = pane.text->controller().inputTraits();
            pane.text->setLineAnnotations({});
            pane.text->setDecorations({});
            traits.setReadOnly(false);
            pane.text->setText(newui::fromWide(pane.diff->text));
            traits.setReadOnly(true);
            applyColors(pane);
        }
        filling_ = false;
        colorStrip();
        showCurrent();
    }

    void DiffView::beforeDestruction()
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        if (loop)
        {
            loop.cancelPosts(this);
        }
        newui::SubView::beforeDestruction();
    }

    void DiffView::setLook(const std::string& appearanceLanguage)
    {
        language_ = appearanceLanguage;
        applyLook();
    }

    void DiffView::applyLook()
    {
        using CodeToolsVsix::EditorAppearance;
        lookPending_ = false;
        const EditorAppearance::Resolved look = EditorAppearance::fromSettings(CodeToolsVsix::Settings::instance()).resolved(language_, newui::UIColorManager::isDarkMode());
        for (Pane& pane : panes_)
        {
            CodeToolsVsix::applyEditorLook(*pane.text, look);
            pane.text->setStyleSheet(CodeToolsVsix::highlightStyleSheet(look).release());   // it owns it, and frees the last one
        }
        for (DiffText* text : { &diff_.unified, &diff_.before, &diff_.after })
        {
            text->color();
        }
        for (std::size_t i = sideBySide() ? kOld : kUnified; i <= (sideBySide() ? kNew : kUnified); ++i)
        {
            applyColors(panes_[i]);
        }
        colorStrip();
    }

    void DiffView::setSource(const std::string& relative, DiffKind kind)
    {
        relative_ = relative;
        kind_ = kind;
        stage_->setText(kind == DiffKind::Staged ? "Unstage Change" : "Stage Change");
        stage_->setVisible(kind == DiffKind::Unstaged || kind == DiffKind::Staged);
        revert_->setVisible(kind == DiffKind::Committed || kind == DiffKind::Unstaged);
        need<newui::Label>("gitDiffOldTitle")->setText(kind == DiffKind::Unstaged ? "Staging area" : "Last commit");
        need<newui::Label>("gitDiffNewTitle")->setText(kind == DiffKind::Staged ? "Staging area" : "Now");
    }

    void DiffView::setCompared(const std::string& relative, DiffPair pair)
    {
        setSource(relative, DiffKind::Compared);
        pair_ = std::move(pair);
        const auto name = [](const std::string& commit, const std::string& file) { return commit.empty() ? std::string("No such file") : file + " in " + commit.substr(0, kShortCommit); };
        need<newui::Label>("gitDiffOldTitle")->setText(name(pair_.from, pair_.oldRelative.empty() ? relative : pair_.oldRelative));
        need<newui::Label>("gitDiffNewTitle")->setText(name(pair_.to, relative));
    }

    void DiffView::setGiven(GivenSides given)
    {
        setSource(given.relative, DiffKind::Given);
        given_ = std::move(given);
        need<newui::Label>("gitDiffOldTitle")->setText(given_.beforeTitle);
        need<newui::Label>("gitDiffNewTitle")->setText(given_.afterTitle);
        for (std::size_t i = 0; i < kChoices; ++i)
        {
            choices_[i]->setVisible(i < given_.choices.size());
            choices_[i]->setText(i < given_.choices.size() ? given_.choices[i] : std::string());
        }
        need<newui::SubView>("gitDiffHeader")->updateLayout();
        if (!filled_)
        {
            settingLayout_ = true;
            layout_->setSelectedIndex(1);
            settingLayout_ = false;
        }
    }

    void DiffView::setDiff(DiffTexts texts, const std::string& note)
    {
        if (kind_ == DiffKind::Given)
        {
            for (DiffText* text : { &texts.unified, &texts.before, &texts.after })
            {
                text->twoSides = true;
                text->color();
            }
        }
        const DiffText& diff = texts.unified;
        const std::string sides = kind_ == DiffKind::Compared ? pair_.title : kind_ == DiffKind::Given ? given_.title : kind_ == DiffKind::Committed ? "last commit and now" : kind_ == DiffKind::Staged ? "last commit and staged" : "staged and now";
        const std::string count = diff.changes.empty() ? note : std::to_string(diff.changes.size()) + (diff.changes.size() == 1 ? " change" : " changes");
        title_->setText(relative_ + ": " + sides + "   " + count);
        for (newui::Button* button : { stage_, revert_, previous_, next_ })
        {
            button->setEnabled(!diff.changes.empty());
        }
        if (filled_ && texts.before.text == diff_.before.text && texts.after.text == diff_.after.text)
        {
            return;
        }
        const std::size_t at = filled_ ? currentChange() : 0;
        filled_ = true;
        diff_ = std::move(texts);
        row_ = 0;
        fill();
        const std::size_t changes = diff_.unified.changes.size();
        if (changes > 0)
        {
            goTo(at < changes ? at : changes - 1);
        }
    }

    void DiffView::applyColors(Pane& pane)
    {
        using newui::UIColorManager;
        using newui::UIColorRole;
        const DiffText& diff = *pane.diff;
        const bool sides = kind_ == DiffKind::Given;
        std::vector<newui::text::TextStyleRange> ranges;
        ranges.reserve(diff.colored.size());
        for (const DiffText::Colored& part : diff.colored)
        {
            if (const char* style = CodeToolsVsix::highlightStyleName(part.style))
            {
                ranges.push_back({ part.start, part.length, style });
            }
        }
        pane.text->setStyledRanges(std::move(ranges));
        pane.text->setLineAnnotations(diff.tints);
        pane.text->setDecorations(diff.words);

        std::vector<newui::GutterLabel> labels;
        for (const DiffText::Row& row : diff.rows)
        {
            const auto number = [](std::size_t line) { return line > 0 ? std::to_string(line) : std::string(); };
            newui::GutterLabel label;
            label.numbers = { number(row.oldNumber), number(row.newNumber) };
            if (&pane != &panes_[kUnified])
            {
                label.numbers.erase(label.numbers.begin() + (&pane == &panes_[kOld] ? 1 : 0));
            }
            const auto look = [&](const char* sign, UIColorRole ink, UIColorRole background) {
                label.sign = sign;
                label.signColor = UIColorManager::colorFor(ink);
                label.background = UIColorManager::colorFor(background);
            };
            switch (row.kind)
            {
                case DiffText::RowKind::Heading:
                    label.background = UIColorManager::colorFor(UIColorRole::TitleBackground);
                    break;
                case DiffText::RowKind::Same:
                case DiffText::RowKind::Filler:
                    break;
                case DiffText::RowKind::Removed:
                    look(sides ? "" : "-", UIColorRole::DiffRemovedMark, sides ? UIColorRole::MergeMineBackground : UIColorRole::DiffRemovedBackground);
                    break;
                case DiffText::RowKind::Added:
                    look(sides ? "" : "+", UIColorRole::DiffAddedMark, sides ? UIColorRole::MergeTheirsBackground : UIColorRole::DiffAddedBackground);
                    break;
                case DiffText::RowKind::Reindented:
                    look("~", UIColorRole::DiffReindentedMark, UIColorRole::DiffReindentedBackground);
                    break;
            }
            labels.push_back(std::move(label));
        }
        pane.text->foldingController()->setGutterLabels(std::move(labels));
    }

    void DiffView::colorStrip()
    {
        using newui::UIColorManager;
        using newui::UIColorRole;
        const DiffText& diff = sideBySide() ? diff_.after : diff_.unified;
        const bool sides = kind_ == DiffKind::Given;
        std::vector<CodeToolsVsix::MinimapStrip::Mark> marks;
        for (std::size_t i = 0; i < diff.rows.size(); ++i)
        {
            switch (diff.rows[i].kind)
            {
                case DiffText::RowKind::Heading:
                case DiffText::RowKind::Same:
                    break;
                case DiffText::RowKind::Filler:   // the old text has a line there
                case DiffText::RowKind::Removed:
                    marks.push_back({ i, UIColorManager::colorFor(sides ? UIColorRole::MergeMineText : UIColorRole::DiffRemovedMark) });
                    break;
                case DiffText::RowKind::Added:
                    marks.push_back({ i, UIColorManager::colorFor(sides ? UIColorRole::MergeTheirsText : UIColorRole::DiffAddedMark) });
                    break;
                case DiffText::RowKind::Reindented:
                    marks.push_back({ i, UIColorManager::colorFor(UIColorRole::DiffReindentedMark) });
                    break;
            }
        }
        strip_->setLineCount(diff.rows.size());
        strip_->setMarks(std::move(marks));
    }

    void DiffView::useCaret(std::size_t index)
    {
        const Pane& pane = panes_[index];
        if (filling_ || (index != kUnified) != sideBySide() || pane.diff->rows.empty())
        {
            return;
        }
        const std::size_t row = pane.diff->rowAt(pane.text->caret().position().offset());
        used_ = index;
        if (row != row_)
        {
            row_ = row;
            showCurrent();
        }
    }

    void DiffView::showCurrent()
    {
        strip_->setCaretLine(row_);
        const std::vector<DiffText::Row>& rows = panes_[used_].diff->rows;
        const std::size_t change = currentChange();
        std::vector<newui::ChangeMark> bars;
        for (std::size_t i = 0; i < rows.size() && change != DiffText::kNoChange; ++i)
        {
            if (rows[i].change != change || rows[i].kind == DiffText::RowKind::Heading)
            {
                continue;
            }
            if (bars.empty() || bars.back().line + bars.back().count != i)
            {
                bars.push_back({ i, 0, newui::ChangeMarkKind::Changed });
            }
            ++bars.back().count;
        }
        for (Pane& pane : panes_)
        {
            if ((&pane != &panes_[kUnified]) == sideBySide())
            {
                pane.text->foldingController()->setChangeMarks(bars);
            }
        }
    }

    std::size_t DiffView::currentChange() const
    {
        return panes_[used_].diff->changeFrom(row_);
    }

    std::size_t DiffView::openLine() const
    {
        const std::vector<DiffText::Row>& rows = panes_[used_].diff->rows;
        return row_ < rows.size() ? rows[row_].newLine : 1;
    }

    void DiffView::step(int direction)
    {
        const std::size_t count = diff_.unified.changes.size();
        if (count == 0)
        {
            return;
        }
        const std::size_t at = currentChange();
        // From a line above a change, next is that one.
        const DiffText::Row& row = panes_[used_].diff->rows[row_];
        const bool inside = row.change == at && row.kind != DiffText::RowKind::Heading;
        goTo(direction > 0 ? (inside ? (at + 1) % count : at) : (at + count - 1) % count);
    }

    void DiffView::goTo(std::size_t change)
    {
        const std::size_t row = panes_[used_].diff->rowOf(change);
        filling_ = true;
        following_ = true;
        for (Pane& pane : panes_)
        {
            if ((&pane != &panes_[kUnified]) != sideBySide())
            {
                continue;
            }
            const std::size_t offset = pane.diff->rows[row].offset;
            pane.text->selection().clear();
            pane.text->caret().setPosition(newui::text::TextPosition(offset));
            newui::TextController& controller = pane.text->controller();
            controller.ensureLayoutUpToDate();
            const newui::text::TextLayoutEngine& layout = controller.layoutEngine();
            setScroll(pane, layout.lineTop(layout.lineAt(offset)) - controller.textArea().height() / 3.0f);
        }
        filling_ = false;
        following_ = false;
        row_ = row;
        showCurrent();
    }

    void DiffView::setScroll(Pane& pane, float top)
    {
        pane.scroll->vBar()->setValue(top > 0.0f ? top : 0.0f);
        pane.text->keepScrollPosition();
    }

    void DiffView::follow(const Pane& from, Pane& to)
    {
        if (following_ || filling_ || !sideBySide())
        {
            return;
        }
        following_ = true;
        from.text->controller().ensureLayoutUpToDate();
        to.text->controller().ensureLayoutUpToDate();
        // By row: a character from another font can make a line higher on one side.
        const newui::text::TextLayoutEngine& a = from.text->controller().layoutEngine();
        const newui::text::TextLayoutEngine& b = to.text->controller().layoutEngine();
        const float top = from.scroll->vBar()->value();
        const std::size_t line = a.lineAtY(top);
        if (line < b.lineCount())
        {
            setScroll(to, b.lineTop(line) + top - a.lineTop(line));
        }
        following_ = false;
    }

    std::wstring DiffView::text() const
    {
        return diff_.unified.text;
    }

    void DiffView::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        static constexpr const char* kKinds[] = { "heading", "same", "removed", "added", "reindented", "filler" };
        // Side by side: the old one's, then the new one's, for each row.
        const std::size_t first = sideBySide() ? kOld : kUnified;
        const std::size_t last = sideBySide() ? kNew : kUnified;
        for (std::size_t i = 0; i < panes_[first].diff->rows.size(); ++i)
        {
            for (std::size_t index = first; index <= last; ++index)
            {
                const DiffText& diff = *panes_[index].diff;
                const DiffText::Row& row = diff.rows[i];
                const std::size_t end = diff.endOf(i);
                newui::AutomationItem item;
                item.kind = kKinds[static_cast<std::size_t>(row.kind)];
                item.text = newui::wideToUtf8(diff.text.substr(row.offset, end - row.offset));
                item.parent = std::to_string(row.oldNumber) + "|" + std::to_string(row.newNumber);
                for (const DiffText::Badge& badge : diff.badges)
                {
                    if (badge.row == i)
                    {
                        item.detail = badge.text;
                    }
                }
                for (const newui::text::TextDecoration& word : diff.words)
                {
                    if (word.start >= row.offset && word.start < end)
                    {
                        item.detail += (item.detail.empty() ? "" : "|") + newui::wideToUtf8(diff.text.substr(word.start, word.length));
                    }
                }
                out.push_back(std::move(item));
            }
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
        DiffView* shown = view();
        if (shown == nullptr || command != EditorCommand::Copy)
        {
            return false;
        }
        shown->copy();
        return true;
    }

    bool DiffEditor::documentText(std::wstring& out) const
    {
        const DiffView* shown = view();
        out = shown != nullptr ? shown->text() : std::wstring();
        return shown != nullptr;
    }
}
