#include "MergeView.h"

#include "MergeResultModel.h"

#include <CppEditor.h>
#include <CppHighlight.h>
#include <EditorAppearance.h>
#include <HighlightController.h>
#include <Settings.h>

#include <git/changes.h>
#include <git/conflicts.h>

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/segmentedcontrol.h>
#include <newui/textfolding.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <algorithm>
#include <stdexcept>

namespace codetools
{
    using newui::UIColorManager;
    using newui::UIColorRole;
    using Kind = git::MergePart::Kind;
    using RowKind = git::MergePane::RowKind;

    namespace
    {
        constexpr const char* kCheck = "\xE2\x9C\x93";

        std::string counted(std::size_t count, const std::string& one, const std::string& several)
        {
            return std::to_string(count) + " " + (count == 1 ? one : several);
        }

        CodeToolsVsix::HighlightLexer lexerFor(const std::string& relative)
        {
            using Editor = CodeToolsVsix::CppEditor;
            CodeToolsVsix::HighlightLexer lexer;
            switch (Editor::fileKindFor(newui::utf8ToWide(relative)))
            {
            case Editor::FileKind::Cpp:
                lexer = CodeToolsVsix::cppLexer();
                break;
            case Editor::FileKind::CMake:
                lexer = CodeToolsVsix::cmakeLexer();
                break;
            case Editor::FileKind::Bob:
                lexer = CodeToolsVsix::bobLexer();
                break;
            case Editor::FileKind::Python:
                lexer = CodeToolsVsix::pythonLexer();
                break;
            case Editor::FileKind::Plain:
                break;
            }
            // A fold would hide a conflict.
            lexer.cppFolds = false;
            lexer.folds = nullptr;
            return lexer;
        }
    }

    void MergeData::read(const std::string& mine, const std::string& base, const std::string& theirs, const lex::Language* language)
    {
        std::wstring texts[3];
        if (!git::textOf(mine, texts[0]) || !git::textOf(theirs, texts[1]) || !git::textOf(base, texts[2]))
        {
            note = "Not a UTF-8 text file: it can't be merged by line";
            return;
        }
        merge = git::readMerge(texts[0], texts[2], texts[1], current);
        for (const git::Conflict& conflict : git::findConflicts(current))
        {
            mineLabel = conflict.mineLabel;
            theirsLabel = conflict.theirsLabel;
        }
        mineLabel = mineLabel.empty() ? L"mine" : mineLabel;
        theirsLabel = theirsLabel.empty() ? L"theirs" : theirsLabel;
        if (language == nullptr)
        {
            return;
        }
        for (const git::MergeSide side : { git::MergeSide::Mine, git::MergeSide::Theirs, git::MergeSide::Base })
        {
            const git::Lines& lines = merge.side(side);
            std::wstring text;
            for (const std::wstring& line : lines)
            {
                text += line + L"\n";
            }
            lex::SyntaxHighlighter highlighter(*language);
            highlighter.setText(std::move(text));
            std::vector<Colored>& to = colors[static_cast<std::size_t>(side)];
            for (std::size_t i = 0; i < lines.size(); ++i)
            {
                for (const lex::HighlightSpan& span : highlighter.spans(i))
                {
                    if (span.style != lex::StyleId::Default && span.length > 0)
                    {
                        to.push_back({ i, span.column, span.length, span.style });
                    }
                }
            }
        }
    }

    template <typename T>
    T* MergeView::need(const std::string& name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error("MergeView: mergeeditor.newui has no view named \"" + name + "\"");
        }
        return view;
    }

    MergeView::MergeView()
    {
        setName("mergeView");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("mergeeditor"));
        if (content == nullptr)
        {
            throw std::runtime_error("MergeView: mergeeditor.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        text_ = need<newui::Label>("mergeText");
        previous_ = need<newui::Button>("mergePrevious");
        nextConflict_ = need<newui::Button>("mergeNext");
        undo_ = need<newui::Button>("mergeUndo");
        before_ = need<newui::Button>("mergeShowBefore");
        layout_ = need<newui::SegmentedControl>("mergeLayout");
        save_ = need<newui::Button>("mergeSave");
        stage_ = need<newui::Button>("mergeStage");
        hookPane(kMine, "mergeMine");
        hookPane(kBefore, "mergeBefore");
        hookPane(kTheirs, "mergeTheirs");
        hookPane(kResult, "mergeResult");
        need<newui::Label>("mergeBeforeTitle")->setText("Before both changes");

        model_ = new MergeResultModel();
        panes_[kResult].text->setModel(model_);
        connect(model_->onPlacesChanged, [this](MergeResultModel&) {
            next_.clear();
            changed();
            return newui::SyncReturn::Ignored;
        });
        connect(model_->onRefused, [this](MergeResultModel&, const std::string& why) {
            onSay(*this, why);
            return newui::SyncReturn::Ignored;
        });
        newui::TextFoldingController& result = *panes_[kResult].text->foldingController();
        connect(result.onEditStateChanged, [this](newui::TextController&) {
            if (!filling_ && data_ != nullptr)
            {
                showCurrent();
            }
            return newui::SyncReturn::Ignored;
        });
        connect(result.onLineLinkClicked, [this](newui::TextFoldingController&, std::size_t part, std::size_t label) {
            const auto actions = headActions(part);
            if (label < actions.size())
            {
                later([this, part, action = actions[label].second]() { act(part, action); });
            }
            return newui::SyncReturn::Handled;
        });
        // The heads aren't in the text.
        connect(result.onCopying, [this](newui::TextController&, const newui::text::TextRange& range, std::u16string& copied) {
            for (std::size_t i = model_->places().size(); i-- > 0;)
            {
                const std::size_t head = model_->firstOffset(i);
                if (model_->isConflict(i) && head >= range.start() && head < range.end() && copied.size() == range.length())
                {
                    std::u16string without;
                    for (std::size_t k = 0; k < copied.size(); ++k)
                    {
                        const std::size_t part = model_->partAt(range.start() + k);
                        if (!model_->isConflict(part) || model_->firstOffset(part) != range.start() + k)
                        {
                            without += copied[k];
                        }
                    }
                    copied = std::move(without);
                    return newui::SyncReturn::Handled;
                }
            }
            return newui::SyncReturn::Ignored;
        });
        for (const PaneIndex index : { kMine, kTheirs })
        {
            newui::TextFoldingController& side = *panes_[index].text->foldingController();
            connect(side.onLineLinkClicked, [this, index](newui::TextFoldingController&, std::size_t part, std::size_t) {
                later([this, index, part]() {
                    if (part < model_->places().size())
                    {
                        model_->takeSide(part, sideOf(index));
                        goToPart(part);
                    }
                });
                return newui::SyncReturn::Handled;
            });
            connect(side.onGutterLabelClicked, [this, index](newui::TextFoldingController&, std::size_t line) {
                if (line < panes_[index].content.rows.size())
                {
                    const git::MergePane::Row row = panes_[index].content.rows[line];
                    later([this, index, row]() {
                        if (row.part >= model_->places().size())
                        {
                            return;
                        }
                        if (model_->isConflict(row.part))
                        {
                            model_->takeLine(row.part, { sideOf(index), row.line });
                            goToPart(row.part);
                        }
                        else
                        {
                            model_->toggle(row.part);
                        }
                    });
                }
                return newui::SyncReturn::Handled;
            });
        }
        for (std::size_t i = 0; i < kPanes; ++i)
        {
            connect(panes_[i].scroll->vBar()->onValueChanged, [this, i](newui::ScrollBar&) {
                follow(static_cast<PaneIndex>(i));
                return newui::SyncReturn::Ignored;
            });
        }
        using CodeToolsVsix::Settings;
        panes_[kBefore].side->setVisible(false);
        layout_->setSelectedIndex(Settings::instance().getString(Settings::kMergeLayout) == L"in the middle" ? 1 : 0);
        arrange();
        connect(layout_->onSelectionChanged, [this](newui::SegmentedControl&) {
            arrange();
            onLayoutChosen(*this, layout_->selectedIndex() == 1);
            later([this]() { goTo(currentConflict()); });
            return newui::SyncReturn::Handled;
        });
        connect(before_->onClick, [this](newui::Control&) {
            panes_[kBefore].side->setVisible(before_->isChecked());
            arrange();
            fillSides();
            later([this]() { goTo(currentConflict()); });
            return newui::SyncReturn::Handled;
        });
        connect(previous_->onClick, [this](newui::Control&) {
            step(-1);
            return newui::SyncReturn::Handled;
        });
        connect(nextConflict_->onClick, [this](newui::Control&) {
            step(1);
            return newui::SyncReturn::Handled;
        });
        connect(undo_->onClick, [this](newui::Control&) {
            undo();
            return newui::SyncReturn::Handled;
        });
        connect(save_->onClick, [this](newui::Control&) {
            later([this]() {
                bool ok = false;
                onSave.syncCallFirst(*this, ok);
            });
            return newui::SyncReturn::Handled;
        });
        connect(stage_->onClick, [this](newui::Control&) {
            later([this]() { onStage(*this); });
            return newui::SyncReturn::Handled;
        });
        connect(Settings::instance().onChanged, [this](Settings&, const std::string& key) {
            if (key.rfind(CodeToolsVsix::EditorAppearance::kKeyPrefix, 0) == 0 && !lookPending_)
            {
                lookPending_ = true;
                later([this]() { applyLook(); });
            }
            return newui::SyncReturn::Ignored;
        });
        connect(UIColorManager::instance().onThemeChanged, [this](newui::UIColorManager&) {
            applyLook();
            return newui::SyncReturn::Ignored;
        });
    }

    void MergeView::hookPane(PaneIndex index, const char* name)
    {
        const std::string base = name;
        Pane& pane = panes_[index];
        pane.side = need<newui::SubView>(base + "Side");
        pane.scroll = need<newui::ScrollView>(base + "Scroll");
        pane.text = need<newui::TextFoldingControl>(base);
        pane.text->setWordWrap(false);
        pane.text->foldingController()->setChangeLaneVisible(true);
        pane.text->controller().inputTraits().setReadOnly(index != kResult);
        pane.text->setHighlightsCurrentLine(index == kResult);
    }

    void MergeView::beforeDestruction()
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        if (loop)
        {
            loop.cancelPosts(this);
        }
        highlight_.reset();
        newui::SubView::beforeDestruction();
    }

    void MergeView::later(std::function<void()> work)
    {
        newui::RunLoop::current().post(this, std::move(work));
    }

    git::MergeSide MergeView::sideOf(PaneIndex index) const
    {
        return index == kMine ? git::MergeSide::Mine : index == kTheirs ? git::MergeSide::Theirs : git::MergeSide::Base;
    }

    newui::TextFoldingControl& MergeView::resultText() const
    {
        return *panes_[kResult].text;
    }

    void MergeView::arrange()
    {
        const bool middle = layout_->selectedIndex() == 1;
        const bool before = panes_[kBefore].side->isVisible();
        auto* body = need<newui::SubView>("mergeBody");
        auto grid = std::make_unique<newui::GridLayout>();
        grid->setColumnSpacing(kPaneGap);
        grid->setRowSpacing(kPaneGap);
        std::vector<PaneIndex> top = { kMine };
        if (before)
        {
            top.push_back(kBefore);
        }
        if (middle)
        {
            top.push_back(kResult);
        }
        top.push_back(kTheirs);
        grid->addStarRow();
        for (std::size_t i = 0; i < top.size(); ++i)
        {
            grid->addStarColumn();
            panes_[top[i]].side->setLayoutParams(std::make_unique<newui::GridLayoutParams>(0, i));
        }
        if (!middle)
        {
            grid->addStarRow();
            auto below = std::make_unique<newui::GridLayoutParams>(1, 0);
            below->setColumnSpan(top.size());
            panes_[kResult].side->setLayoutParams(std::move(below));
        }
        body->setLayout(std::move(grid));
        body->updateLayout();
    }

    void MergeView::setFile(const std::string& relative, const std::string& appearanceLanguage)
    {
        relative_ = relative;
        language_ = appearanceLanguage;
        need<newui::Label>("mergeResultTitle")->setText("Result: " + relative);
        highlight_ = std::make_unique<CodeToolsVsix::HighlightController>(resultText(), &CodeToolsVsix::analyzePlainText);
        if (const CodeToolsVsix::HighlightLexer lexer = lexerFor(relative); lexer.language != nullptr)
        {
            highlight_->setLexer(lexer);
        }
        highlight_->setLanguage(appearanceLanguage);
        applyLook();
    }

    void MergeView::setNames(MergeNames names)
    {
        if (names == names_)
        {
            return;
        }
        names_ = std::move(names);
        need<newui::Label>("mergeMineTitle")->setText(names_.mine);
        need<newui::Label>("mergeTheirsTitle")->setText(names_.theirs);
        marksWanted_ = true;
        if (data_ != nullptr)
        {
            changed();
        }
    }

    void MergeView::applyLook()
    {
        using CodeToolsVsix::EditorAppearance;
        lookPending_ = false;
        const EditorAppearance::Resolved look = EditorAppearance::fromSettings(CodeToolsVsix::Settings::instance()).resolved(language_, UIColorManager::isDarkMode());
        for (std::size_t i = 0; i < kPanes; ++i)
        {
            CodeToolsVsix::applyEditorLook(*panes_[i].text, look);
            if (i != kResult)
            {
                panes_[i].text->setStyleSheet(CodeToolsVsix::highlightStyleSheet(look).release());   // it owns it, and frees the last one
            }
        }
        if (highlight_ != nullptr)
        {
            highlight_->refreshTheme();
        }
        if (data_ != nullptr)
        {
            fillSides();
            marksWanted_ = true;
            changed();
        }
    }

    void MergeView::setData(std::shared_ptr<const MergeData> data)
    {
        const std::size_t at = data_ != nullptr ? currentConflict() : 0;
        data_ = std::move(data);
        current_ = data_->current;
        waiting_ = kNoPart;
        next_.clear();
        conflicts_.clear();
        for (std::size_t i = 0; i < data_->merge.parts.size(); ++i)
        {
            if (data_->merge.parts[i].kind == Kind::Conflict)
            {
                conflicts_.push_back(i);
            }
        }
        filling_ = true;
        marksWanted_ = true;
        model_->load(data_->merge);
        filling_ = false;
        fillSides();
        changed();
        later([this, at]() { goTo(at); });   // once it has a size
    }

    void MergeView::fillSides()
    {
        if (data_ == nullptr)
        {
            return;
        }
        filling_ = true;
        const bool before = panes_[kBefore].side->isVisible();
        for (const PaneIndex index : { kMine, kBefore, kTheirs })
        {
            Pane& pane = panes_[index];
            pane.content = git::paneOf(data_->merge, sideOf(index), before);
            pane.text->setLineAnnotations({});
            pane.text->setDecorations({});
            pane.text->foldingController()->setLineLinks({});
            auto& traits = pane.text->controller().inputTraits();
            traits.setReadOnly(false);
            pane.text->setText(newui::fromWide(pane.content.text));
            traits.setReadOnly(true);
            colorSide(index);
        }
        filling_ = false;
        showSides();
    }

    void MergeView::colorSide(PaneIndex index)
    {
        Pane& pane = panes_[index];
        const git::Lines& lines = data_->merge.side(sideOf(index));
        std::vector<std::size_t> offsets(lines.size(), kNoPart);
        for (const git::MergePane::Row& row : pane.content.rows)
        {
            if (row.number > 0)
            {
                offsets[row.number - 1] = row.offset;
            }
        }
        std::vector<newui::text::TextStyleRange> ranges;
        for (const MergeData::Colored& part : data_->colors[static_cast<std::size_t>(sideOf(index))])
        {
            const char* style = CodeToolsVsix::highlightStyleName(part.style);
            if (style != nullptr && offsets[part.line] != kNoPart)
            {
                ranges.push_back({ offsets[part.line] + part.column, part.length, style });
            }
        }
        pane.text->setStyledRanges(std::move(ranges));
        std::vector<newui::text::TextDecoration> words;
        for (const auto& [offset, length] : pane.content.words)
        {
            newui::text::TextDecoration word;
            word.start = offset;
            word.length = length;
            word.kind = newui::text::TextDecorationKind::Background;
            word.color = UIColorManager::colorFor(index == kMine ? UIColorRole::MergeMineWordBackground : UIColorRole::MergeTheirsWordBackground);
            words.push_back(word);
        }
        pane.text->setDecorations(std::move(words));
    }

    void MergeView::showSides()
    {
        const std::vector<MergeResultModel::Place>& places = model_->places();
        for (const PaneIndex index : { kMine, kBefore, kTheirs })
        {
            if (!panes_[index].side->isVisible())
            {
                continue;
            }
            const git::MergeSide side = sideOf(index);
            const Kind own = index == kMine ? Kind::Mine : Kind::Theirs;
            const newui::Color ink = UIColorManager::colorFor(index == kMine ? UIColorRole::MergeMineText : index == kTheirs ? UIColorRole::MergeTheirsText : UIColorRole::MutedText);
            const newui::Color head = UIColorManager::colorFor(index == kMine     ? UIColorRole::MergeMineHeadBackground
                                                               : index == kTheirs ? UIColorRole::MergeTheirsHeadBackground
                                                                                  : UIColorRole::MergeSeparatorBackground);
            const newui::Color tint = UIColorManager::colorFor(index == kMine     ? UIColorRole::MergeMineBackground
                                                               : index == kTheirs ? UIColorRole::MergeTheirsBackground
                                                                                  : UIColorRole::MergeSeparatorBackground);
            const std::string name = index == kMine ? names_.shortMine : index == kTheirs ? names_.shortTheirs : "Before both changes";
            std::vector<newui::text::LineAnnotation> tints;
            std::vector<newui::GutterLabel> labels;
            std::vector<newui::LineLinks> links;
            for (const git::MergePane::Row& row : panes_[index].content.rows)
            {
                const git::MergePart& part = data_->merge.parts[row.part];
                const MergeResultModel::Place& place = places[row.part];
                newui::GutterLabel label;
                label.numbers = { row.number > 0 ? std::to_string(row.number) : std::string() };
                newui::text::LineAnnotation line;
                line.offset = row.offset;
                const bool mine = part.kind == own && index != kBefore;
                switch (row.kind)
                {
                case RowKind::Head:
                    line.text = name + (part.span(side).count == 0 ? ": no lines" : "");
                    line.color = ink;
                    line.lineBackground = head;
                    label.background = head;
                    if (index != kBefore)
                    {
                        const bool all = git::allPicked(part, place.picks, side);
                        links.push_back({ row.offset, row.part, { all ? "Take Out" : "Take " + name }, ink, head });
                    }
                    break;
                case RowKind::Filler:
                    line.hatch = UIColorManager::colorFor(UIColorRole::DiffFillerHatch);
                    break;
                case RowKind::Gone:
                    line.text = counted(part.base.count, "line", "lines") + " taken out here";
                    line.color = ink;
                    [[fallthrough]];
                case RowKind::Line:
                    if (part.kind == Kind::Conflict || (mine && place.taken) || (index == kBefore && part.kind != Kind::Same))
                    {
                        line.lineBackground = tint;
                        label.background = tint;
                    }
                    if (index != kBefore && (part.kind == Kind::Conflict || (mine && row.line == 0)))
                    {
                        const bool in = part.kind == Kind::Conflict ? std::find(place.picks.begin(), place.picks.end(), git::MergePick{ side, row.line }) != place.picks.end()
                                                                    : place.taken;
                        label.sign = in ? kCheck : "+";
                        label.signColor = ink;
                        label.clickable = true;
                    }
                    break;
                }
                labels.push_back(std::move(label));
                if (row.kind != RowKind::Line || !line.lineBackground.isNull())
                {
                    tints.push_back(std::move(line));
                }
            }
            newui::TextFoldingController& folding = *panes_[index].text->foldingController();
            panes_[index].text->setLineAnnotations(std::move(tints));
            folding.setGutterLabels(std::move(labels));
            folding.setLineLinks(std::move(links));
        }
        shownCurrent_ = kNoPart;
    }

    std::vector<std::pair<std::string, MergeView::HeadAction>> MergeView::headActions(std::size_t part) const
    {
        std::vector<std::pair<std::string, HeadAction>> actions;
        if (part >= model_->places().size())
        {
            return actions;
        }
        const MergeResultModel::Place& place = model_->places()[part];
        const git::MergePart& of = data_->merge.parts[part];
        if (!place.edited && git::allPicked(of, place.picks, git::MergeSide::Mine) && git::allPicked(of, place.picks, git::MergeSide::Theirs))
        {
            actions.push_back({ (place.picks.front().side == git::MergeSide::Mine ? names_.shortTheirs : names_.shortMine) + " First", HeadAction::Swap });
        }
        if (place.settled)
        {
            actions.push_back({ "Start Over", HeadAction::StartOver });
        }
        else
        {
            actions.push_back({ "Leave Empty", HeadAction::LeaveEmpty });
        }
        if (offersClaude_)
        {
            actions.push_back({ "Ask Claude", HeadAction::Ask });
        }
        return actions;
    }

    std::string MergeView::headText(std::size_t part) const
    {
        const MergeResultModel::Place& place = model_->places()[part];
        const git::MergePart& of = data_->merge.parts[part];
        const std::string mine = newui::toLowerCase(names_.shortMine);
        const std::string theirs = newui::toLowerCase(names_.shortTheirs);
        std::size_t number = 0;
        while (conflicts_[number] != part)
        {
            ++number;
        }
        const std::string start = "Conflict " + std::to_string(number + 1) + ": ";
        if (waiting_ == part)
        {
            return start + "Claude is combining both sides...";
        }
        if (!place.settled)
        {
            return start + "nothing taken yet";
        }
        if (place.edited)
        {
            return start + (place.marked ? "there are conflict markers in it" : "edited by hand");
        }
        if (place.picks.empty())
        {
            return start + "left empty";
        }
        std::size_t fromMine = 0;
        for (const git::MergePick& pick : place.picks)
        {
            fromMine += pick.side == git::MergeSide::Mine ? 1 : 0;
        }
        const std::size_t fromTheirs = place.picks.size() - fromMine;
        const bool allMine = git::allPicked(of, place.picks, git::MergeSide::Mine);
        const bool allTheirs = git::allPicked(of, place.picks, git::MergeSide::Theirs);
        const auto some = [](bool all, std::size_t count, const std::string& name) { return all ? name : std::to_string(count) + " of " + name; };
        const bool mineFirst = place.picks.front().side == git::MergeSide::Mine;
        std::string said = fromMine == 0     ? some(allTheirs, fromTheirs, theirs)
                           : fromTheirs == 0 ? some(allMine, fromMine, mine)
                           : mineFirst       ? some(allMine, fromMine, mine) + ", then " + some(allTheirs, fromTheirs, theirs)
                                             : some(allTheirs, fromTheirs, theirs) + ", then " + some(allMine, fromMine, mine);
        if (twice(part))
        {
            said += ". Similar lines twice: check them";
        }
        return start + said;
    }

    bool MergeView::twice(std::size_t part) const
    {
        const MergeResultModel::Place& place = model_->places()[part];
        return place.settled && !place.edited && git::pickedTwice(data_->merge, part, place.picks);
    }

    void MergeView::showResult()
    {
        using namespace CodeToolsVsix;
        const newui::text::PieceTree text = model_->snapshot();
        const std::vector<MergeResultModel::Place>& places = model_->places();
        std::vector<newui::text::TextStyleRange> ranges;
        std::vector<newui::LineLinks> links;
        std::vector<newui::GutterLabel> labels(text.lineCount());
        const newui::Color head = UIColorManager::colorFor(UIColorRole::MergeSeparatorBackground);
        shownHeads_.clear();
        for (std::size_t i = 0; i < places.size(); ++i)
        {
            const Kind kind = data_->merge.parts[i].kind;
            if (kind == Kind::Conflict)
            {
                const std::size_t at = model_->firstOffset(i);
                const std::size_t line = text.lineOfOffset(at);
                ranges.push_back({ at, 1, kMergeSeparatorStyleName, headText(i) });
                newui::LineLinks link{ at, i, {}, newui::Color::null(), head };
                for (const auto& [label, action] : headActions(i))
                {
                    link.labels.push_back(label);
                }
                links.push_back(std::move(link));
                labels[line].background = head;
                shownHeads_.push_back(line);
                continue;
            }
            if ((kind != Kind::Mine && kind != Kind::Theirs) || !places[i].taken || places[i].edited)
            {
                continue;
            }
            const std::size_t end = model_->endOffset(i);
            for (std::size_t line = text.lineOfOffset(places[i].start); line < text.lineCount() && text.lineStart(line) < end; ++line)
            {
                const std::size_t next = line + 1 < text.lineCount() ? text.lineStart(line + 1) : text.length();
                ranges.push_back({ text.lineStart(line), next - text.lineStart(line), kind == Kind::Mine ? kMineStyleName : kTheirsStyleName });
            }
        }
        std::size_t number = 0;
        std::size_t heads = 0;
        for (std::size_t line = 0; line < labels.size(); ++line)
        {
            const bool isHead = heads < shownHeads_.size() && shownHeads_[heads] == line;
            heads += isHead ? 1 : 0;
            labels[line].numbers = { isHead ? std::string() : std::to_string(++number) };
        }
        resultText().setStyleLayer(HighlightController::kHostLayer, std::move(ranges));
        resultText().foldingController()->setGutterLabels(std::move(labels));
        resultText().foldingController()->setLineLinks(std::move(links));
        shownLines_ = text.lineCount();
        shownCurrent_ = kNoPart;
    }

    void MergeView::changed()
    {
        if (data_ == nullptr || filling_)
        {
            return;
        }
        // The marks move with typing by themselves: set again only when they say something else.
        const std::vector<MergeResultModel::Place>& places = model_->places();
        bool other = marksWanted_ || places.size() != shown_.size();
        for (std::size_t i = 0; i < places.size() && !other; ++i)
        {
            other = !places[i].sameState(shown_[i]);
        }
        if (other)
        {
            showSides();
        }
        if (other || model_->snapshot().lineCount() != shownLines_)
        {
            showResult();
        }
        shown_ = places;
        marksWanted_ = false;
        showCurrent();
        onStateChanged(*this);
    }

    std::size_t MergeView::currentConflict() const
    {
        const newui::text::TextPosition caret = panes_[kResult].text->caret().position();
        const std::size_t offset = caret.isValid() ? caret.offset() : 0;
        for (std::size_t i = 0; i < conflicts_.size(); ++i)
        {
            const std::size_t part = conflicts_[i];
            const std::size_t end = model_->endOffset(part);
            if (offset < end || (offset == model_->places()[part].start && offset == end))
            {
                return i;
            }
        }
        return conflicts_.empty() ? 0 : conflicts_.size() - 1;
    }

    void MergeView::showCurrent()
    {
        const std::size_t open = model_->openCount();
        const std::size_t at = currentConflict();
        std::size_t oneSided = 0;
        for (const git::MergePart& part : data_->merge.parts)
        {
            oneSided += part.kind == Kind::Mine || part.kind == Kind::Theirs ? 1 : 0;
        }
        const std::string count = std::to_string(conflicts_.size());
        std::string said = !next_.empty()        ? next_
                           : conflicts_.empty()  ? "No conflicts in this file."
                           : open == 0           ? "Every conflict here is settled."
                                                 : "Conflict " + std::to_string(at + 1) + " of " + count + (open == conflicts_.size() ? "" : ", " + std::to_string(open) + " left") + ".";
        if (next_.empty() && !conflicts_.empty() && twice(conflicts_[at]))
        {
            said += "  Similar lines twice!";
        }
        else if (next_.empty() && oneSided > 0)
        {
            said += "  " + counted(oneSided, "other change", "other changes") + " merged.";
        }
        text_->setText(said);
        const bool several = conflicts_.size() > 1;
        previous_->setEnabled(several);
        nextConflict_->setEnabled(several);
        undo_->setEnabled(model_->canUndo());
        save_->setEnabled(isChanged());
        stage_->setText(next_.empty() ? stageText_ : nextButton_);
        stage_->setVisible(next_.empty() || !nextButton_.empty());
        stage_->setEnabled(!next_.empty() || open == 0);
        const std::size_t part = conflicts_.empty() ? kNoPart : conflicts_[at];
        if (part == shownCurrent_ || part == kNoPart)
        {
            return;
        }
        shownCurrent_ = part;
        for (std::size_t i = 0; i < kPanes; ++i)
        {
            newui::ChangeMark mark;
            if (i == kResult)
            {
                const newui::text::PieceTree text = model_->snapshot();
                mark.line = text.lineOfOffset(model_->firstOffset(part));
                mark.count = 1 + model_->linesOf(part).size();
            }
            else if (panes_[i].content.firstRow.size() > part)
            {
                mark.line = panes_[i].content.firstRow[part];
                mark.count = (part + 1 < panes_[i].content.firstRow.size() ? panes_[i].content.firstRow[part + 1] : panes_[i].content.rows.size()) - mark.line;
            }
            panes_[i].text->foldingController()->setChangeMarks({ mark });
        }
    }

    void MergeView::act(std::size_t part, HeadAction action)
    {
        if (part >= model_->places().size())
        {
            return;
        }
        switch (action)
        {
        case HeadAction::Swap:
            model_->swapSides(part);
            break;
        case HeadAction::StartOver:
            model_->startOver(part);
            break;
        case HeadAction::LeaveEmpty:
            model_->leaveEmpty(part);
            break;
        case HeadAction::Ask:
            onAsk(*this, part);
            break;
        }
    }

    void MergeView::setPurpose(const std::string& button, bool ask)
    {
        stageText_ = button;
        offersClaude_ = ask;
    }

    void MergeView::setNext(const std::string& text, const std::string& button)
    {
        next_ = text;
        nextButton_ = button;
        showCurrent();
    }

    void MergeView::setWaiting(std::size_t part)
    {
        waiting_ = part;
        showResult();
        showCurrent();
    }

    std::wstring MergeView::savedText() const
    {
        return model_->savedText(data_->mineLabel, data_->theirsLabel);
    }

    bool MergeView::isChanged() const
    {
        return data_ != nullptr && !model_->isClean();
    }

    void MergeView::saved(std::wstring current)
    {
        current_ = std::move(current);
        model_->markClean();
        showCurrent();
        onStateChanged(*this);
    }

    bool MergeView::undo()
    {
        return resultText().undo();
    }

    bool MergeView::redo()
    {
        return resultText().redo();
    }

    void MergeView::step(int direction)
    {
        const std::size_t count = conflicts_.size();
        if (count > 0)
        {
            const std::size_t at = currentConflict();
            goTo(direction > 0 ? (at + 1) % count : (at + count - 1) % count);
        }
    }

    void MergeView::goTo(std::size_t conflict)
    {
        if (conflict >= conflicts_.size())
        {
            return;
        }
        const std::size_t part = conflicts_[conflict];
        Pane& result = panes_[kResult];
        const std::size_t head = model_->firstOffset(part);
        // On its lines; on the head without any.
        const std::size_t start = model_->places()[part].start;
        filling_ = true;
        result.text->selection().clear();
        result.text->caret().setPosition(newui::text::TextPosition(start < model_->endOffset(part) ? start : head));
        filling_ = false;
        newui::TextController& controller = result.text->controller();
        controller.ensureLayoutUpToDate();
        setScroll(result, controller.layoutEngine().lineTop(controller.layoutEngine().lineAt(head)) - kAnchor);
        follow(kResult);
        showWords(part);
        showCurrent();
        if (newui::RootView* root = rootView())
        {
            root->takeKeyboard(result.text);
        }
    }

    void MergeView::goToPart(std::size_t part)
    {
        goTo(static_cast<std::size_t>(std::find(conflicts_.begin(), conflicts_.end(), part) - conflicts_.begin()));
    }

    void MergeView::showWords(std::size_t part)
    {
        float left = 0.0f;
        float most = -1.0f;   // the first changed word of either side stays in view
        for (const PaneIndex index : { kMine, kTheirs })
        {
            const Pane& pane = panes_[index];
            const std::size_t first = pane.content.rows[pane.content.firstRow[part]].offset;
            const std::size_t end = part + 1 < pane.content.firstRow.size() ? pane.content.rows[pane.content.firstRow[part + 1]].offset : pane.content.text.size();
            newui::TextController& controller = pane.text->controller();
            controller.ensureLayoutUpToDate();
            for (const auto& [offset, length] : pane.content.words)
            {
                if (offset >= first && offset < end)
                {
                    const float word = controller.documentRectAt(offset).left();
                    const float needed = controller.documentRectAt(offset + length).left() + kWordMargin - controller.textArea().width();
                    const float start = word > kBeforeWord ? word - kBeforeWord : 0.0f;
                    most = most < 0.0f || start < most ? start : most;
                    left = needed > left ? needed : left;
                }
            }
        }
        left = left < most ? left : (most > 0.0f ? most : 0.0f);
        for (const PaneIndex index : { kMine, kBefore, kTheirs })
        {
            panes_[index].scroll->hBar()->setValue(left);
            panes_[index].text->keepScrollPosition();
        }
    }

    void MergeView::setScroll(Pane& pane, float top)
    {
        pane.scroll->vBar()->setValue(top > 0.0f ? top : 0.0f);
        pane.text->keepScrollPosition();
    }

    float MergeView::topOf(const Pane& pane, std::size_t part) const
    {
        const newui::text::TextLayoutEngine& layout = pane.text->controller().layoutEngine();
        const bool isResult = &pane == &panes_[kResult];
        if (part >= model_->places().size())
        {
            return layout.contentHeight();
        }
        if (isResult)
        {
            return layout.lineTop(layout.lineAt(model_->firstOffset(part)));
        }
        const std::size_t row = pane.content.firstRow[part];
        return row < pane.content.rows.size() ? layout.lineTop(layout.lineAt(pane.content.rows[row].offset)) : layout.contentHeight();
    }

    void MergeView::follow(PaneIndex from)
    {
        if (following_ || filling_ || data_ == nullptr || model_->places().empty())
        {
            return;
        }
        following_ = true;
        for (Pane& pane : panes_)
        {
            pane.text->controller().ensureLayoutUpToDate();
        }
        // The part at the anchor, and how far into it.
        const float scrolled = panes_[from].scroll->vBar()->value();
        const float anchor = scrolled < kAnchor ? scrolled : kAnchor;   // at the top all are: a head there stays in view
        const float at = scrolled + anchor;
        std::size_t low = 0;
        std::size_t high = model_->places().size();
        while (high - low > 1)
        {
            const std::size_t middle = (low + high) / 2;
            (topOf(panes_[from], middle) <= at ? low : high) = middle;
        }
        const float top = topOf(panes_[from], low);
        const float height = topOf(panes_[from], low + 1) - top;
        const float part = height > 0.0f ? (at - top) / height : 0.0f;
        const float into = part < 1.0f ? part : 1.0f;   // the last part may end above the anchor
        for (std::size_t i = 0; i < kPanes; ++i)
        {
            if (i != from && panes_[i].side->isVisible())
            {
                const float start = topOf(panes_[i], low);
                setScroll(panes_[i], start + into * (topOf(panes_[i], low + 1) - start) - anchor);
            }
        }
        following_ = false;
    }

    void MergeView::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        for (const std::size_t part : conflicts_)
        {
            newui::AutomationItem item;
            item.kind = model_->isOpen(part) ? "open" : "settled";
            item.text = headText(part);
            for (const std::wstring& line : model_->linesOf(part))
            {
                item.detail += newui::wideToUtf8(line) + "\n";
            }
            out.push_back(std::move(item));
        }
    }

    MergeEditor::MergeEditor(HWND parent)
    {
        constexpr float kInitialSize = 100.0f;
        auto root = std::make_unique<newui::RootView>(parent, CodeToolsVsix::NativeEditManager::moduleHandle(),
                                                      newui::Rect(0.0f, 0.0f, kInitialSize, kInitialSize), "gitMergeRoot");
        root->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* view = new MergeView();
        view->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        root->addChild(view);
        if (!root->initialize())
        {
            return;   // no RootView: windowHandle() reports the failure
        }
        // The view goes with the root, which this editor owns: the subscription can't outlive it.
        view->onStateChanged.add([this](MergeView&) {
            notifyStateChanged();
            return newui::SyncReturn::Ignored;
        });
        setRootView(std::move(root));
    }

    MergeView* MergeEditor::view() const
    {
        newui::RootView* root = getRootView();
        return root != nullptr ? dynamic_cast<MergeView*>(root->findView("mergeView")) : nullptr;
    }

    bool MergeEditor::load(const wchar_t*, std::size_t)
    {
        return false;
    }

    bool MergeEditor::save(const wchar_t*, std::size_t)
    {
        MergeView* shown = view();
        bool ok = false;
        if (shown != nullptr)
        {
            shown->onSave.syncCallFirst(*shown, ok);
        }
        return ok;
    }

    bool MergeEditor::isDirty() const
    {
        const MergeView* shown = view();
        return shown != nullptr && shown->isChanged();
    }

    bool MergeEditor::canUndo() const
    {
        const MergeView* shown = view();
        return shown != nullptr && shown->result().canUndo();
    }

    bool MergeEditor::canRedo() const
    {
        const MergeView* shown = view();
        return shown != nullptr && shown->result().canRedo();
    }

    bool MergeEditor::execCommand(EditorCommand command, std::uint32_t, const EditorCommandArgs*)
    {
        MergeView* shown = view();
        if (shown == nullptr)
        {
            return false;
        }
        switch (command)
        {
        case EditorCommand::Undo:
            return shown->undo();
        case EditorCommand::Redo:
            return shown->redo();
        case EditorCommand::Copy:
            return shown->resultText().copy();
        case EditorCommand::Cut:
            return shown->resultText().cut();
        case EditorCommand::Paste:
            return shown->resultText().paste();
        default:
            return false;
        }
    }

    bool MergeEditor::documentText(std::wstring& out) const
    {
        const MergeView* shown = view();
        out = shown != nullptr && shown->data() != nullptr ? shown->savedText() : std::wstring();
        return shown != nullptr;
    }
}
