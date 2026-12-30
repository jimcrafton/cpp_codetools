#include "HighlightController.h"

#include "Settings.h"

#include <newui/fontmanager.h>
#include <newui/uicolormanager.h>
#include <newui/viewstyle.h>
#include <newui/utils.h>

#include <algorithm>
#include <set>
#include <tuple>
#include <condition_variable>
#include <map>
#include <thread>
#include <utility>

namespace CodeToolsVsix
{
    newui::Color colorFromArgb(std::uint32_t argb)
    {
        return newui::Color(((argb >> 16) & 0xFF) / 255.0f, ((argb >> 8) & 0xFF) / 255.0f,
            (argb & 0xFF) / 255.0f, ((argb >> 24) & 0xFF) / 255.0f);
    }

    std::uint32_t argbFromColor(const newui::Color& color)
    {
        const auto byte = [](float value) {
            const float clamped = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
            return static_cast<std::uint32_t>(clamped * 255.0f + 0.5f);
        };
        return (byte(color.a) << 24) | (byte(color.r) << 16) | (byte(color.g) << 8) | byte(color.b);
    }

    const char* highlightStyleName(lex::StyleId style)
    {
        switch (style) {
        case lex::StyleId::Comment: return "comment";
        case lex::StyleId::Keyword: return "keyword";
        case lex::StyleId::Constant: return "constant";
        case lex::StyleId::String: return "string";
        case lex::StyleId::Number: return "number";
        case lex::StyleId::Operator: return "operator";
        case lex::StyleId::Punctuation: return "punctuation";
        case lex::StyleId::Preprocessor: return "preprocessor";
        case lex::StyleId::Identifier: return "identifier";
        case lex::StyleId::PropertyName: return "propertyName";
        case lex::StyleId::Error: return "error";
        case lex::StyleId::Type: return "type";
        case lex::StyleId::Function: return "function";
        default: return nullptr;   // Default and Count: the control's own look
        }
    }

    void applyEditorLook(newui::TextFoldingControl& control, const EditorAppearance::Resolved& look)
    {
        const auto part = [&look](EditorAppearance::Item item) {
            const auto it = look.parts.find(item);
            return it == look.parts.end() ? newui::Color::null() : colorFromArgb(it->second.color);
        };
        constexpr float kPixelsPerPoint = 96.0f / 72.0f;
        constexpr float kDefaultPixels = 14.0f;
        const float pixels = look.size > 0.0 ? static_cast<float>(look.size) * kPixelsPerPoint : kDefaultPixels;
        if (!look.family.empty() && newui::FontManager::isAvailable(look.family)) {
            control.setFont(newui::Font(look.family, pixels));
        }
        else {
            control.setFont(newui::FontManager::monospaceFont(pixels));
        }
        const newui::Color text = part(EditorAppearance::Item::Text);
        if (text.isNull()) {
            control.controller().setTextRole("");   // back to the theme's text color
        }
        else {
            control.controller().setTextColor(text);
            control.caret().setColor(text);
        }
        if (auto* style = dynamic_cast<newui::ThemedEditStyle*>(&control.style())) {
            style->setCodeBackground(part(EditorAppearance::Item::Background));
            style->setSelectionColor(part(EditorAppearance::Item::Selection));
            style->setCurrentLineColor(part(EditorAppearance::Item::CurrentLine));
            style->setLineNumberColor(part(EditorAppearance::Item::LineNumbers));
            style->markDirty();
        }
        control.redraw();
    }

    CodeColors codeColors(const EditorAppearance::Resolved& look)
    {
        using Item = EditorAppearance::Item;
        const auto background = look.parts.find(Item::Background);
        const auto text = look.parts.find(Item::Text);
        CodeColors colors;
        colors.background = background != look.parts.end() ? colorFromArgb(background->second.color)
                                                           : newui::UIColorManager::colorFor(newui::UIColorRole::TitleBackground);   // closest fit for a code panel
        if (text != look.parts.end()) {
            colors.text = colorFromArgb(text->second.color);
        } else if (background != look.parts.end()) {
            colors.text = newui::Color(colors.background.luminosity() > 0.18f ? 0x000000u : 0xFFFFFFu, false);
        } else {
            colors.text = newui::UIColorManager::colorFor(newui::UIColorRole::WindowText);
        }
        return colors;
    }

    std::unique_ptr<newui::TextStyleSheet> highlightStyleSheet(const lex::Theme& theme, int fadeStrength)
    {
        EditorAppearance::Resolved look;
        look.theme = theme;
        return highlightStyleSheet(look, fadeStrength);
    }

    std::unique_ptr<newui::TextStyleSheet> highlightStyleSheet(const EditorAppearance::Resolved& look, int fadeStrength)
    {
        using Item = EditorAppearance::Item;
        const lex::Theme& theme = look.theme;
        const auto part = [&look](Item item) -> const EditorAppearance::Look* {
            const auto it = look.parts.find(item);
            return it == look.parts.end() ? nullptr : &it->second;
        };
        auto sheet = std::make_unique<newui::TextStyleSheet>();
        for (std::size_t i = 0; i < lex::kStyleCount; ++i) {
            const lex::StyleId id = static_cast<lex::StyleId>(i);
            const char* name = highlightStyleName(id);
            if (name == nullptr) {
                continue;
            }
            const lex::TextStyle& token = theme.style(id);
            auto* style = new newui::TextStyle(name);
            style->setColor(colorFromArgb(token.foreground));
            if ((token.background >> 24) != 0) {
                style->setBackgroundColor(colorFromArgb(token.background));
            }
            style->setBold((token.font & lex::FontFlag_Bold) != 0);
            style->setItalic((token.font & lex::FontFlag_Italic) != 0);
            style->setUnderline((token.font & lex::FontFlag_Underline) != 0);
            sheet->addStyle(style);
        }
        const std::vector<std::string> semantic = EditorAppearance::semanticStyles(look);
        std::set<std::string> added;
        for (std::size_t i = 0; i < semantic.size(); ++i) {
            if (semantic[i].empty() || !added.insert(semantic[i]).second) {
                continue;
            }
            const std::optional<EditorAppearance::Look> meaning = EditorAppearance::semanticLook(look,
                static_cast<cpptools::SemanticKind>(i >> cpptools::kSemanticModifierCount),
                static_cast<std::uint8_t>(i & ((std::size_t(1) << cpptools::kSemanticModifierCount) - 1)));
            auto* style = new newui::TextStyle(semantic[i]);
            style->setColor(colorFromArgb(meaning->color));
            style->setBold(meaning->bold);
            style->setItalic(meaning->italic);
            style->setUnderline(meaning->underline);
            sheet->addStyle(style);
        }
        auto* link = new newui::TextStyle(kLinkStyleName);
        link->setColor(newui::UIColorManager::colorFor(newui::UIColorRole::LinkText));
        link->setUnderline(true);
        sheet->addStyle(link);

        // The squiggle's own color, translucent, behind the whole line - where the problems are.
        constexpr float kProblemLineTint = 0.16f;
        auto* problem = new newui::TextStyle(kProblemStyleName);
        problem->setDecoration(newui::text::TextDecorationKind::Squiggle);
        problem->setDecorationColor(colorFromArgb(theme.problemUnderline));
        newui::Color problemTint = colorFromArgb(theme.problemUnderline);
        problemTint.a = kProblemLineTint;
        problem->setLineBackgroundColor(problemTint);
        sheet->addStyle(problem);

        // Green, a shade that reads on the theme's background.
        const std::uint32_t background = theme.background;
        const unsigned brightness = (((background >> 16) & 0xFF) + ((background >> 8) & 0xFF) + (background & 0xFF)) / 3;
        const std::uint32_t warningColor = part(Item::WarningSquiggle) != nullptr ? part(Item::WarningSquiggle)->color
                                                                                  : (brightness < 128 ? 0xFF6CC070u : 0xFF2E8B2Eu);
        auto* warning = new newui::TextStyle(kWarningStyleName);
        warning->setDecoration(newui::text::TextDecorationKind::Squiggle);
        warning->setDecorationColor(colorFromArgb(warningColor));
        newui::Color warningTint = colorFromArgb(warningColor);
        warningTint.a = kProblemLineTint;
        warning->setLineBackgroundColor(warningTint);
        sheet->addStyle(warning);
        for (const auto& [name, loud] : { std::make_pair(kQuietProblemStyleName, problem), std::make_pair(kQuietWarningStyleName, warning) }) {
            auto* quiet = new newui::TextStyle(name);
            quiet->setDecoration(loud->decoration());
            quiet->setDecorationColor(loud->decorationColor());
            quiet->setShowsAnnotation(false);
            sheet->addStyle(quiet);
        }

        // A translucent tint (white on a dark theme, black on a light one) - the text's own colors show
        // through, and the current match is the stronger of the two.
        const bool dark = brightness < 128;
        auto* match = new newui::TextStyle(kMatchStyleName);
        match->setBackgroundColor(dark ? newui::Color(1.0f, 1.0f, 1.0f, 0.16f) : newui::Color(0.0f, 0.0f, 0.0f, 0.12f));
        sheet->addStyle(match);
        auto* current = new newui::TextStyle(kCurrentMatchStyleName);
        current->setBackgroundColor(dark ? newui::Color(1.0f, 1.0f, 1.0f, 0.38f) : newui::Color(0.0f, 0.0f, 0.0f, 0.30f));
        sheet->addStyle(current);
        // Replace's preview: the same tints, the old text struck through and faded toward the background.
        newui::Color replacedWash = colorFromArgb(theme.background);
        replacedWash.a = 0.45f;
        for (const auto& [name, tint] : { std::make_pair(kReplacedMatchStyleName, match->backgroundColor()),
                                          std::make_pair(kCurrentReplacedMatchStyleName, current->backgroundColor()) }) {
            auto* replaced = new newui::TextStyle(name);
            replaced->setBackgroundColor(tint);
            replaced->setStrikethrough(true);
            replaced->setOverlayColor(replacedWash);
            sheet->addStyle(replaced);
        }

        // The theme's own accent role (HighlightBackground - the closest thing to an "accent" this
        // framework has; the Rename button, FindReplaceController.cpp, borrows the same role)
        // rather than a new hardcoded hue, so it tracks the active theme automatically - at the
        // exact same translucency as kMatchStyleName just above (reused, not a new invented
        // opacity), so only the hue differs, distinguishing it from Find's own neutral tint.
        newui::Color occurrenceColor = newui::UIColorManager::colorFor(newui::UIColorRole::HighlightBackground);
        occurrenceColor.a = dark ? 0.16f : 0.12f;
        if (part(Item::Occurrence) != nullptr) {
            occurrenceColor = colorFromArgb(part(Item::Occurrence)->color);
        }
        auto* occurrence = new newui::TextStyle(kOccurrenceStyleName);
        occurrence->setBackgroundColor(occurrenceColor);
        sheet->addStyle(occurrence);

        // The jump target: the same accent role, stronger than the occurrence tint, over the whole line.
        newui::Color targetColor = newui::UIColorManager::colorFor(newui::UIColorRole::HighlightBackground);
        targetColor.a = dark ? 0.30f : 0.24f;
        auto* target = new newui::TextStyle(kTargetStyleName);
        target->setLineBackgroundColor(targetColor);
        sheet->addStyle(target);
        newui::Color spanColor = targetColor;
        spanColor.a = dark ? 0.55f : 0.45f;
        auto* targetSpan = new newui::TextStyle(kTargetSpanStyleName);
        targetSpan->setBackgroundColor(spanColor);
        sheet->addStyle(targetSpan);

        // Code the preprocessor skipped: a faint tint over the whole line.
        auto* inactive = new newui::TextStyle(kInactiveStyleName);
        inactive->setLineBackgroundColor(part(Item::Inactive) != nullptr ? colorFromArgb(part(Item::Inactive)->color)
                                                                         : (dark ? newui::Color(1.0f, 1.0f, 1.0f, 0.07f) : newui::Color(0.0f, 0.0f, 0.0f, 0.06f)));
        // the note after the line is drawn in the decoration color (no decoration is set): a muted one
        inactive->setDecorationColor(newui::UIColorManager::colorFor(newui::UIColorRole::DisabledText));
        sheet->addStyle(inactive);
        // The same, with the text faded: the theme background laid over it keeps each token's hue.
        auto* inactiveFaded = new newui::TextStyle(kInactiveFadedStyleName);
        inactiveFaded->setLineBackgroundColor(inactive->lineBackgroundColor());
        inactiveFaded->setDecorationColor(inactive->decorationColor());
        newui::Color wash = colorFromArgb(theme.background);
        wash.a = static_cast<float>(std::clamp(fadeStrength, 0, 100)) / 100.0f;
        inactiveFaded->setOverlayColor(wash);
        sheet->addStyle(inactiveFaded);

        using Role = newui::UIColorRole;
        const auto mergeStyle = [&sheet](const char* name, Role line, bool head, Role note = Role::MutedText) {
            auto* style = new newui::TextStyle(name);
            style->setLineBackgroundColor(newui::UIColorManager::colorFor(line));
            if (head) {
                style->setColor(newui::UIColorManager::colorFor(Role::MutedText));
                style->setDecorationColor(newui::UIColorManager::colorFor(note));   // no decoration is set: only the note's
            }
            sheet->addStyle(style);
        };
        mergeStyle(kMineHeadStyleName, Role::MergeMineHeadBackground, true, Role::MergeMineText);
        mergeStyle(kMineStyleName, Role::MergeMineBackground, false);
        mergeStyle(kTheirsHeadStyleName, Role::MergeTheirsHeadBackground, true, Role::MergeTheirsText);
        mergeStyle(kTheirsStyleName, Role::MergeTheirsBackground, false);
        mergeStyle(kMergeSeparatorStyleName, Role::MergeSeparatorBackground, true);
        for (const auto& [name, role] : { std::make_pair(kMineWordStyleName, Role::MergeMineWordBackground),
                                          std::make_pair(kTheirsWordStyleName, Role::MergeTheirsWordBackground) }) {
            auto* word = new newui::TextStyle(name);
            word->setBackgroundColor(newui::UIColorManager::colorFor(role));
            sheet->addStyle(word);
        }
        return sheet;
    }

    void addProblemRange(std::vector<newui::text::TextStyleRange>& ranges, std::size_t textSize,
        std::size_t start, std::size_t length, const char* style)
    {
        if (textSize == 0) {
            return;
        }
        if (length == 0) {
            length = 1;
            start = start < textSize ? start : textSize - 1;
        }
        ranges.push_back({ start, length, style });
    }

    void appendStyleRanges(const lex::Language& language, const std::wstring& text,
        std::vector<newui::text::TextStyleRange>& ranges)
    {
        lex::SyntaxHighlighter highlighter(language);
        highlighter.setText(text);
        for (std::size_t line = 0; line < highlighter.lineCount(); ++line) {
            const std::size_t lineStart = highlighter.lineStart(line);
            for (const lex::HighlightSpan& span : highlighter.spans(line)) {
                if (span.isProblem()) {
                    addProblemRange(ranges, text.size(), lineStart + span.column, span.length);
                }
                const char* name = highlightStyleName(span.style);
                if (name != nullptr && span.length != 0) {
                    ranges.push_back({ lineStart + span.column, span.length, name });
                }
            }
        }
    }

    std::vector<newui::text::TextStyleRange> shiftRangesThroughEdit(
        const std::vector<newui::text::TextStyleRange>& ranges,
        const newui::text::PieceTree& oldText, const newui::text::PieceTree& newText)
    {
        const std::size_t oldLength = oldText.length();
        const std::size_t newLength = newText.length();
        const std::size_t shorter = oldLength < newLength ? oldLength : newLength;
        const std::size_t prefix = oldText.commonPrefixLength(newText);
        const std::size_t suffix = oldText.commonSuffixLength(newText, shorter - prefix);
        const std::size_t editEnd = oldLength - suffix;   // in the old text
        const std::ptrdiff_t change = static_cast<std::ptrdiff_t>(newLength) - static_cast<std::ptrdiff_t>(oldLength);

        std::vector<newui::text::TextStyleRange> shifted;
        shifted.reserve(ranges.size());
        for (const newui::text::TextStyleRange& range : ranges) {
            const std::size_t end = range.start + range.length;
            if (end <= prefix) {
                shifted.push_back(range);
            } else if (range.start >= editEnd) {
                newui::text::TextStyleRange moved = range;
                moved.start = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(range.start) + change);
                shifted.push_back(std::move(moved));
            }   // else it touches the edit: dropped
        }
        return shifted;
    }

    HighlightController::HighlightController(newui::TextFoldingControl& control, HighlightAnalyzer analyzer)
        : control_(control), analyzer_(std::move(analyzer)), state_(std::make_shared<State>())
    {
        connectModel();
    }

    HighlightController::HighlightController(newui::TextFoldingControl& control, HighlightLexer lexer)
        : control_(control), state_(std::make_shared<State>())
    {
        connectModel();
        startDocument(std::move(lexer));
    }

    // What the worker lexing a document shares with the controller. `dropped`, `running`, ... are for whoever holds the
    // mutex; the document is the worker's while one runs.
    struct HighlightController::LexWork
    {
        struct Edit
        {
            newui::text::TextEdit edit;
            newui::text::PieceTree after;
            std::size_t serial = 0;
        };

        LexWork(HighlightLexer lexer, const newui::text::PieceTree& text, std::size_t serial_)
            : language(lexer.language), document(std::move(lexer), text), serial(serial_) {}

        // Tells the document of the edits taken; the lock is not needed for it.
        void apply(const std::vector<Edit>& taken)
        {
            for (const Edit& one : taken) {
                document.edit(one.edit, one.after);
                serial = one.serial;
            }
        }

        std::mutex mutex;
        std::condition_variable stopped;                  // running is false again
        std::vector<Edit> edits;                          // not told the document yet
        std::pair<std::size_t, std::size_t> onScreen;
        bool running = false;
        bool settling = false;                            // see startLexing()
        bool dropped = false;                             // the controller has another

        const lex::Language* const language;
        HighlightDocument document;
        std::size_t serial = 0;                           // of the last edit the document has
    };

    void HighlightController::connectModel()
    {
        control_.model().onAfterChar.add([this, state = state_](newui::text::TextModel&, std::size_t offset, char16_t, newui::text::CharChangeKind kind) {
            if (state->alive) {
                const bool inserted = kind == newui::text::CharChangeKind::Inserted;
                handleEdit({ offset, inserted ? std::size_t(0) : std::size_t(1), inserted ? std::size_t(1) : std::size_t(0) });
            }
            return newui::SyncReturn::Ignored;
        });
        control_.model().onAfterRangeChanged.add([this, state = state_](newui::text::TextModel&, const newui::text::TextRange& range,
                                                     const std::u16string& replacement) {
            if (state->alive) {
                handleEdit({ range.start(), range.length(), replacement.size() });
            }
            return newui::SyncReturn::Ignored;
        });
        // Typing and setText() both change the model. The lambda holds the state, not just this, so
        // it stays harmless after the controller is gone.
        control_.model().onChanged.add([this, state = state_](newui::Model&) {
            if (state->alive) {
                handleTextChanged();
            }
            return newui::SyncReturn::Ignored;
        });
    }

    HighlightController::~HighlightController()
    {
        {
            std::lock_guard<std::mutex> lock(state_->mutex);   // see postIfAlive() in startPass()
            state_->alive = false;
        }
        const std::shared_ptr<LexWork> work = lexWork_;
        dropLexer();
        if (work != nullptr) {
            // It stops after a few lines. The program may be ending, and the worker reads the languages' static tables.
            std::unique_lock<std::mutex> lock(work->mutex);
            work->stopped.wait(lock, [&work]() { return !work->running; });
        }
        for (newui::RunLoop::TimerHandle timer : { timers_[kColorPass], timers_[kOverlayPass], meaningsTimer_ }) {
            if (timer != newui::RunLoop::kInvalidTimerHandle) {
                loop_->cancelDelayed(timer);
            }
        }
    }

    void HighlightController::setOverlayAnalyzer(OverlayAnalyzer analyzer, std::chrono::milliseconds delay)
    {
        setStagedOverlayAnalyzer([analyzer = std::move(analyzer)](const std::wstring& text, const OverlayAsk&) { return analyzer(text); }, delay);
    }

    void HighlightController::setStagedOverlayAnalyzer(StagedOverlayAnalyzer analyzer, std::chrono::milliseconds delay)
    {
        overlayAnalyzer_ = std::move(analyzer);
        delays_[kOverlayPass] = delay;
    }

    namespace
    {
        // Takes the squiggles out of a first pass's ranges.
        std::vector<newui::text::TextStyleRange> takeProblems(std::vector<newui::text::TextStyleRange>& ranges)
        {
            std::vector<newui::text::TextStyleRange> problems;
            const auto rest = std::stable_partition(ranges.begin(), ranges.end(), [](const newui::text::TextStyleRange& range) {
                return range.style != kProblemStyleName && range.style != kWarningStyleName;
            });
            problems.assign(std::make_move_iterator(rest), std::make_move_iterator(ranges.end()));
            ranges.erase(rest, ranges.end());
            ranges.shrink_to_fit();   // kept as long as the text is shown, and a large file has millions
            return problems;
        }
    }

    void HighlightController::clearOverlayAnalyzer()
    {
        overlayAnalyzer_ = nullptr;
        clearMeanings();
        if (!control_.styleLayer(kOverlayLayer).empty()) {
            control_.setStyleLayer(kOverlayLayer, {});
        }
    }

    void HighlightController::clearMeanings()
    {
        ++meaningsTurn_;
        meanings_.clear();
        control_.clearTokens(newui::TextControl::kParserTokens);
    }

    void HighlightController::setMeanings(std::vector<HighlightDocument::Colors> stretches)
    {
        meanings_.assign(std::make_move_iterator(stretches.begin()), std::make_move_iterator(stretches.end()));
        newui::RunLoop& loop = newui::RunLoop::current();
        applyMeanings(loop ? &loop : nullptr);
    }

    void HighlightController::setAnalyzer(HighlightAnalyzer analyzer)
    {
        dropLexer();
        control_.clearTokens();
        analyzer_ = std::move(analyzer);
    }

    void HighlightController::setLexer(HighlightLexer lexer)
    {
        if (lexWork_ != nullptr && lexWork_->language == lexer.language) {
            return;
        }
        clearAnalyzer();
        startDocument(std::move(lexer));
        newui::RunLoop& loop = newui::RunLoop::current();
        if (loop) {
            scheduleLexing(loop);
            schedule(kColorPass, loop);
        }
    }

    void HighlightController::startDocument(HighlightLexer lexer)
    {
        std::vector<std::string> names;
        for (std::size_t i = 0; i < lex::kStyleCount; ++i) {
            const char* name = highlightStyleName(static_cast<lex::StyleId>(i));
            names.push_back(name != nullptr ? name : "");
        }
        control_.setTokenStyles(std::move(names));
        dropLexer();
        lexWork_ = std::make_shared<LexWork>(std::move(lexer), control_.model().snapshot(), editSerial_);
    }

    void HighlightController::dropLexer()
    {
        if (lexTimer_ != newui::RunLoop::kInvalidTimerHandle) {
            loop_->cancelDelayed(lexTimer_);
            lexTimer_ = newui::RunLoop::kInvalidTimerHandle;
        }
        if (lexWork_ != nullptr) {
            std::lock_guard<std::mutex> lock(lexWork_->mutex);
            lexWork_->dropped = true;
        }
        if (applyTimer_ != newui::RunLoop::kInvalidTimerHandle) {
            loop_->cancelDelayed(applyTimer_);
            applyTimer_ = newui::RunLoop::kInvalidTimerHandle;
        }
        lexWork_ = nullptr;
        unlexed_.clear();
        waiting_.clear();
        settled_.reset();
    }

    void HighlightController::handleEdit(const newui::text::TextEdit& edit)
    {
        ++editSerial_;
        meanings_.clear();   // for the text before; the next pass has them all again
        if (lexWork_ != nullptr) {
            unlexed_.push_back({ edit, editSerial_ });
            for (HighlightDocument::Colors& waiting : waiting_) {
                waiting.edit(edit);
            }
            std::lock_guard<std::mutex> lock(lexWork_->mutex);
            lexWork_->edits.push_back({ edit, control_.model().snapshot(), editSerial_ });
            lexWork_->settling = false;   // the pause starts again
        }
    }

    // Not put off by the next edit, as schedule() is: colors come while typing goes on.
    void HighlightController::scheduleLexing(newui::RunLoop& loop)
    {
        if (lexTimer_ != newui::RunLoop::kInvalidTimerHandle) {
            return;
        }
        loop_ = &loop;
        lexTimer_ = loop.postDelayed(kLexDelay, [this]() {
            lexTimer_ = newui::RunLoop::kInvalidTimerHandle;
            startLexing(*loop_, false);
            return true;   // once
        });
    }

    std::pair<std::size_t, std::size_t> HighlightController::onScreen() const
    {
        const newui::text::TextRange visible = control_.controller().visibleText(control_.controller().textArea().height());
        return { visible.start(), visible.end() };
    }

    std::pair<std::size_t, std::size_t> HighlightController::linesOnScreen() const
    {
        const std::pair<std::size_t, std::size_t> visible = onScreen();
        if (visible.second == 0) {
            return { 0, 0 };
        }
        const newui::text::TextStorage& text = control_.model().storage();
        return { text.lineStart(text.lineOfOffset(visible.first)), text.lineStart(text.lineOfOffset(visible.second) + 1) };
    }

    void HighlightController::applyMeanings(newui::RunLoop* loop)
    {
        const auto began = std::chrono::steady_clock::now();
        const std::pair<std::size_t, std::size_t> visible = linesOnScreen();
        std::stable_partition(meanings_.begin(), meanings_.end(), [&visible](const HighlightDocument::Colors& stretch) {
            return stretch.from < visible.second && stretch.to > visible.first;
        });
        while (!meanings_.empty() && (loop == nullptr || std::chrono::steady_clock::now() - began < kApplyFor)) {
            HighlightDocument::Colors& next = meanings_.front();
            control_.setTokens(next.from, next.to, std::move(next.tokens), newui::TextControl::kParserTokens);
            meanings_.pop_front();
        }
        if (!meanings_.empty() && meaningsTimer_ == newui::RunLoop::kInvalidTimerHandle) {
            loop_ = loop;
            meaningsTimer_ = loop->postDelayed(kApplyEvery, [this]() {
                meaningsTimer_ = newui::RunLoop::kInvalidTimerHandle;
                applyMeanings(loop_);
                return true;   // once
            });
        }
    }

    void HighlightController::startLexing(newui::RunLoop& loop, bool settle)
    {
        if (lexWork_ == nullptr) {
            return;
        }
        const std::pair<std::size_t, std::size_t> visible = onScreen();
        {
            std::lock_guard<std::mutex> lock(lexWork_->mutex);
            lexWork_->onScreen = visible;
            lexWork_->settling = lexWork_->settling || settle;
            if (lexWork_->running) {
                return;   // it looks for more before it ends
            }
            lexWork_->running = true;
        }
        // Posts only while the controller exists: see startPass().
        const auto post = [this, state = state_, loop = &loop, work = lexWork_](std::function<void()> apply) {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->alive) {
                loop->post([this, state, work, apply = std::move(apply)]() {
                    if (state->alive && work == lexWork_) {
                        apply();
                    }
                });
            }
        };
        std::thread([this, work = lexWork_, post, loop = &loop]() {
            using clock = std::chrono::steady_clock;
            const auto handOver = [this, &work, &post, loop](std::vector<HighlightDocument::Colors>&& colors, bool onScreenFirst) {
                if (!colors.empty()) {
                    const auto shared = std::make_shared<std::vector<HighlightDocument::Colors>>(std::move(colors));
                    const std::size_t serial = work->serial;
                    post([this, shared, serial, onScreenFirst, loop]() {
                        takeLexed(*shared, serial, onScreenFirst);
                        applyWaiting(loop);
                    });
                }
            };
            while (true) {
                std::vector<LexWork::Edit> edits;
                std::pair<std::size_t, std::size_t> visible;
                bool settle = false;
                {
                    std::lock_guard<std::mutex> lock(work->mutex);
                    edits.swap(work->edits);
                    visible = work->onScreen;
                    if (work->dropped || (edits.empty() && work->document.done() && !work->settling)) {
                        work->running = false;
                        work->stopped.notify_all();
                        return;
                    }
                    if (edits.empty() && work->document.done()) {
                        settle = true;
                        work->settling = false;
                    }
                }
                if (settle) {
                    const auto settled = std::make_shared<Settled>();
                    settled->result.folds = work->document.folds();
                    settled->problems = work->document.problems();
                    settled->serial = work->serial;
                    post([this, settled]() {
                        settled_ = std::move(*settled);
                        applySettled();
                    });
                    continue;
                }
                work->apply(edits);
                handOver(work->document.lexAhead(visible.first, visible.second), true);
                std::vector<HighlightDocument::Colors> colors;
                const clock::time_point until = clock::now() + kHandoverEvery;
                bool more = true;
                while (more) {
                    for (HighlightDocument::Colors& next : work->document.advance(kLexLines)) {
                        if (!colors.empty() && colors.back().to == next.from) {
                            colors.back().to = next.to;
                            colors.back().tokens.append(std::move(next.tokens));
                        }
                        else {
                            colors.push_back(std::move(next));
                        }
                    }
                    std::lock_guard<std::mutex> lock(work->mutex);
                    more = !work->document.done() && clock::now() < until && work->edits.empty() && !work->dropped;
                }
                handOver(std::move(colors), false);
            }
        }).detach();
    }

    void HighlightController::takeLexed(std::vector<HighlightDocument::Colors>& colors, std::size_t serial, bool onScreenFirst)
    {
        unlexed_.erase(unlexed_.begin(), std::find_if(unlexed_.begin(), unlexed_.end(),
            [serial](const UnlexedEdit& unlexed) { return unlexed.serial > serial; }));
        for (HighlightDocument::Colors& stretch : colors) {
            for (const UnlexedEdit& unlexed : unlexed_) {
                stretch.edit(unlexed.edit);
            }
            for (HighlightDocument::Colors& older : waiting_) {
                older.renew(stretch);   // so the order they are applied in does not matter
            }
        }
        screenDone_ = {};
        waiting_.insert(onScreenFirst ? waiting_.begin() : waiting_.end(), std::make_move_iterator(colors.begin()), std::make_move_iterator(colors.end()));
        const std::pair<std::size_t, std::size_t> visible = onScreen();   // may have scrolled since
        std::lock_guard<std::mutex> lock(lexWork_->mutex);
        lexWork_->onScreen = visible;
    }

    void HighlightController::applyOnScreen()
    {
        const std::pair<std::size_t, std::size_t> visible = onScreen();
        if (visible == screenDone_ || visible.second == 0) {
            return;
        }
        screenDone_ = visible;
        const auto [from, to] = linesOnScreen();
        for (const HighlightDocument::Colors& waiting : waiting_) {
            if (waiting.from < to && waiting.to > from) {
                HighlightDocument::Colors some = waiting.within(from, to);
                control_.setTokens(some.from, some.to, std::move(some.tokens));
            }
        }
    }

    void HighlightController::applyWaiting(newui::RunLoop* loop)
    {
        if (control_.styleSheet() == nullptr) {
            useSheet();
        }
        const bool shown = onScreen().second > 0;
        applyOnScreen();
        const auto began = std::chrono::steady_clock::now();
        auto now = began;
        while (!waiting_.empty() && (loop == nullptr || now - began < kApplyFor)) {
            HighlightDocument::Colors& next = waiting_.front();
            if (next.to - next.from > applyCharacters_) {
                const newui::text::TextStorage& text = control_.model().storage();
                const std::size_t line = text.lineStart(text.lineOfOffset(next.from + applyCharacters_) + 1);
                HighlightDocument::Colors some = next.takeUntil(line < next.to ? line : next.to);
                control_.setTokens(some.from, some.to, std::move(some.tokens));
            }
            else {
                HighlightDocument::Colors some = next.takeUntil(next.to);
                control_.setTokens(some.from, some.to, std::move(some.tokens));
            }
            if (next.from >= next.to) {
                waiting_.pop_front();
            }
            if (shown && loop != nullptr) {
                control_.controller().ensureLayoutUpToDate();   // part of what this costs
            }
            const auto took = std::chrono::steady_clock::now() - now;
            now += took;
            if (took < kApplyFor / 5 && applyCharacters_ < kMostCharacters) {
                applyCharacters_ *= 2;
            }
            else if (took > kApplyFor && applyCharacters_ > kLeastCharacters) {
                applyCharacters_ /= 2;
            }
        }
        if (waiting_.empty()) {
            applySettled();
        }
        else if (applyTimer_ == newui::RunLoop::kInvalidTimerHandle) {
            loop_ = loop;
            applyTimer_ = loop->postDelayed(kApplyEvery, [this]() {
                applyTimer_ = newui::RunLoop::kInvalidTimerHandle;
                applyWaiting(loop_);
                return true;   // once
            });
        }
    }

    void HighlightController::applySettled()
    {
        if (settled_.has_value() && waiting_.empty()) {
            Settled settled = std::move(*settled_);
            settled_.reset();
            if (settled.serial == editSerial_) {
                applyProblemsAndFolds(std::move(settled.result), std::move(settled.problems));
            }
        }
    }

    void HighlightController::refreshLexed()
    {
        std::vector<LexWork::Edit> edits;
        edits.swap(lexWork_->edits);
        lexWork_->apply(edits);
        std::vector<HighlightDocument::Colors> colors = lexWork_->document.advance(static_cast<std::size_t>(-1));
        takeLexed(colors, lexWork_->serial, false);
        settled_.emplace();
        settled_->result.folds = lexWork_->document.folds();
        settled_->problems = lexWork_->document.problems();
        settled_->serial = editSerial_;
        applyWaiting(nullptr);
    }

    void HighlightController::clearAnalyzer()
    {
        analyzer_ = nullptr;
        dropLexer();
        control_.clearTokens();
        for (const std::size_t layer : { kColorsLayer, kLexerLayer }) {
            if (layer < control_.styleLayerCount() && !control_.styleLayer(layer).empty()) {
                control_.setStyleLayer(layer, {});
            }
        }
        if (!control_.folds().empty()) {
            control_.setFolds({});
        }
    }

    void HighlightController::rerun()
    {
        ++state_->generation;
        if (lexWork_ != nullptr) {
            startDocument(lexWork_->document.lexer());
        }
        newui::RunLoop& loop = newui::RunLoop::current();
        if (!loop) {
            refresh();
            return;
        }
        if (lexWork_ != nullptr) {
            scheduleLexing(loop);
        }
        for (int pass = 0; pass < kPasses; ++pass) {
            if (hasPass(pass)) {
                schedule(pass, loop);
            }
        }
    }

    bool HighlightController::hasPass(int pass) const
    {
        return pass == kColorPass ? analyzer_ != nullptr || lexWork_ != nullptr : overlayAnalyzer_ != nullptr;
    }

    void HighlightController::handleTextChanged()
    {
        ++state_->generation;
        if (!control_.styleLayer(kTargetLayer).empty()) {
            // An edit moves the lines and the control would shift the tint badly: drop it now, not at the next pass.
            control_.setStyleLayer(kTargetLayer, {});
        }
        newui::RunLoop& loop = newui::RunLoop::current();
        if (!loop) {
            refresh();
            return;
        }
        // Until a pass lands the control keeps what it has - colors, squiggles and folds moved along
        // with the edit.
        if (lexWork_ != nullptr) {
            scheduleLexing(loop);
        }
        if (hasPass(kColorPass)) {
            schedule(kColorPass, loop);
        }
        if (overlayAnalyzer_) {
            schedule(kOverlayPass, loop);
        }
    }

    void HighlightController::schedule(int pass, newui::RunLoop& loop)
    {
        if (timers_[pass] != newui::RunLoop::kInvalidTimerHandle) {
            loop_->cancelDelayed(timers_[pass]);
        }
        loop_ = &loop;
        timers_[pass] = loop.postDelayed(delays_[pass], [this, pass]() {
            timers_[pass] = newui::RunLoop::kInvalidTimerHandle;
            startPass(pass, *loop_);
            return true;   // once
        });
    }

    void HighlightController::rerunOverlay()
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        if (overlayAnalyzer_ && loop) {
            schedule(kOverlayPass, loop);
        }
    }

    void HighlightController::refresh()
    {
        if (lexWork_ != nullptr) {
            refreshLexed();
        }
        if (!analyzer_ && !overlayAnalyzer_) {
            return;
        }
        const std::wstring text = newui::toWideString(control_.model().snapshot().str());
        if (analyzer_) {
            HighlightResult colors = analyzer_(text);
            std::vector<newui::text::TextStyleRange> problems = takeProblems(colors.ranges);
            applyColors(std::move(colors), std::move(problems), {}, nullptr);
        }
        if (overlayAnalyzer_) {
            meanings_.clear();
            OverlayAsk ask;
            ask.give = [this](HighlightDocument::Colors colors) { meanings_.push_back(std::move(colors)); };
            ask.stale = []() { return false; };
            HighlightOverlay overlay = overlayAnalyzer_(text, ask);
            applyMeanings(nullptr);
            std::vector<newui::text::TextStyleRange> ranges = withInactiveLook(overlay.ranges, fadeInactive_);
            applyOverlay(std::move(overlay), std::move(ranges), {}, nullptr, fadeInactive_);
        }
    }

    void HighlightController::startPass(int pass, newui::RunLoop& loop)
    {
        if (!hasPass(pass)) {
            return;   // taken away since it was scheduled
        }
        if (pass == kColorPass && lexWork_ != nullptr) {
            startLexing(loop, true);
            return;
        }
        PassState& passState = state_->passes[pass];
        if (passState.running) {
            passState.dirty = true;
            return;
        }
        passState.running = true;

        // An O(1) snapshot on this thread; the worker builds the string from it. Once the pass is
        // done, back on the loop: nothing to do if the controller is gone, and a result for text
        // that has changed since is dropped (the pass runs again if it was asked to meanwhile).
        const std::size_t generation = state_->generation.load();
        const newui::text::PieceTree snapshot = control_.model().snapshot();
        auto finish = [this, pass, state = state_, generation](const std::function<void()>& applyResult) {
            state->passes[pass].running = false;
            if (!state->alive) {
                return;
            }
            if (generation == state->generation) {
                applyResult();
            }
            if (state->passes[pass].dirty) {
                state->passes[pass].dirty = false;
                startPass(pass, newui::RunLoop::current());
            }
        };

        // A worker can outlast the controller - an editor closed (or a test finished) while libclang is
        // still parsing - and then its run loop may be gone too, so the post is guarded by the same
        // lock the destructor takes to clear `alive`: it posts only while the controller still exists.
        auto postIfAlive = [state = state_, loop = &loop](std::function<void()> task) {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->alive) {
                loop->post(std::move(task));
            }
        };

        // The worker expands its layer too, with the sheet as of now (the control expands again if it changes).
        const newui::TextStyleSheet* sheet = currentSheet();   // never freed (see currentSheet())
        if (pass == kColorPass) {
            std::thread([this, finish, postIfAlive, analyzer = analyzer_, snapshot, sheet]() {
                struct Done { HighlightResult result; std::vector<newui::text::TextStyleRange> problems; newui::text::ExpandedStyleLayer expanded; };
                auto done = std::make_shared<Done>();
                done->result = analyzer(newui::toWideString(snapshot.str()));
                done->problems = takeProblems(done->result.ranges);
                done->expanded = newui::text::expandStyleLayer(*sheet, done->result.ranges, /*listColors=*/false);
                postIfAlive([this, finish, done, sheet]() {
                    finish([&]() { applyColors(std::move(done->result), std::move(done->problems), std::move(done->expanded), sheet); });
                });
            }).detach();
        } else {
            OverlayAsk ask;
            std::tie(ask.visibleFrom, ask.visibleTo) = linesOnScreen();
            ask.stale = [state = state_, generation]() { return state->generation.load() != generation; };
            ask.give = [this, state = state_, postIfAlive, generation, turn = meaningsTurn_, loop = &loop](HighlightDocument::Colors colors) {
                const auto given = std::make_shared<HighlightDocument::Colors>(std::move(colors));
                postIfAlive([this, state, generation, turn, given, loop]() {
                    if (state->alive && state->generation.load() == generation && turn == meaningsTurn_) {
                        meanings_.push_back(std::move(*given));
                        applyMeanings(loop);
                    }
                });
            };
            std::thread([this, finish, postIfAlive, analyzer = overlayAnalyzer_, ask, snapshot, sheet, fade = fadeInactive_]() {
                struct Done { HighlightOverlay overlay; std::vector<newui::text::TextStyleRange> ranges; newui::text::ExpandedStyleLayer expanded; };
                auto done = std::make_shared<Done>();
                done->overlay = analyzer(newui::toWideString(snapshot.str()), ask);
                done->ranges = withInactiveLook(done->overlay.ranges, fade);
                done->expanded = newui::text::expandStyleLayer(*sheet, done->ranges, /*listColors=*/false);
                postIfAlive([this, finish, done, sheet, fade]() {
                    finish([&]() {
                        applyOverlay(std::move(done->overlay), std::move(done->ranges), std::move(done->expanded), sheet, fade);
                    });
                });
            }).detach();
        }
    }

    void HighlightController::applyColors(HighlightResult&& result, std::vector<newui::text::TextStyleRange>&& problems, newui::text::ExpandedStyleLayer&& expanded,
        const newui::TextStyleSheet* expandedWith)
    {
        if (control_.styleSheet() != currentSheet()) {
            useSheet();
        }
        // The overlay layer is for an older text, maybe, but the control has moved it along with the edits.
        control_.setStyleLayer(kColorsLayer, std::move(result.ranges), std::move(expanded), expandedWith);
        applyProblemsAndFolds(std::move(result), std::move(problems));
    }

    void HighlightController::applyProblemsAndFolds(HighlightResult&& result, std::vector<newui::text::TextStyleRange>&& problems)
    {
        if (control_.styleSheet() != currentSheet()) {
            useSheet();
        }
        if (problemFilter_) {
            problemFilter_(kLexerLayer, problems);
        }
        if (!problems.empty() || (kLexerLayer < control_.styleLayerCount() && !control_.styleLayer(kLexerLayer).empty())) {
            control_.setStyleLayer(kLexerLayer, std::move(problems));
        }

        if (result.foldsValid) {
            std::vector<newui::text::TextFold> folds = std::move(result.folds);
            const std::vector<newui::text::TextFold>& current = control_.folds();
            keepCollapsed(folds, current);
            std::sort(folds.begin(), folds.end(), [](const newui::text::TextFold& a, const newui::text::TextFold& b) {
                return a.start != b.start ? a.start < b.start : a.length > b.length;
            });
            if (folds != current) {
                control_.setFolds(std::move(folds));
            }
        }

        if (onApplied_) {
            onApplied_(result);
        }
    }

    void HighlightController::applyOverlay(HighlightOverlay&& overlay, std::vector<newui::text::TextStyleRange>&& ranges,
        newui::text::ExpandedStyleLayer&& expanded, const newui::TextStyleSheet* expandedWith, bool faded)
    {
        // It is for the text as it is (an older result is dropped before this), so it can show now.
        const bool relooked = faded != fadeInactive_;
        if (relooked) {
            ranges = withInactiveLook(overlay.ranges, fadeInactive_);
        }
        const bool filtered = problemFilter_ && problemFilter_(kOverlayLayer, ranges);
        if (relooked || filtered) {
            control_.setStyleLayer(kOverlayLayer, std::move(ranges));
        } else {
            control_.setStyleLayer(kOverlayLayer, std::move(ranges), std::move(expanded), expandedWith);
        }
        if (onOverlayApplied_) {
            onOverlayApplied_(overlay);
        }
    }

    void keepCollapsed(std::vector<newui::text::TextFold>& folds, const std::vector<newui::text::TextFold>& current)
    {
        // A lookup, not a search of `current` per fold: a 10 MB file has 80,000 folds, and this runs on the UI thread.
        std::vector<std::size_t> collapsed;
        for (const newui::text::TextFold& fold : current) {
            if (fold.collapsed) collapsed.push_back(fold.start);
        }
        std::sort(collapsed.begin(), collapsed.end());
        for (newui::text::TextFold& fold : folds) {
            fold.collapsed = std::binary_search(collapsed.begin(), collapsed.end(), fold.start);
        }
    }

    std::vector<newui::text::TextStyleRange> withInactiveLook(const std::vector<newui::text::TextStyleRange>& ranges, bool fade)
    {
        std::vector<newui::text::TextStyleRange> out = ranges;
        if (fade) {
            for (newui::text::TextStyleRange& range : out) {
                if (range.style == kInactiveStyleName) range.style = kInactiveFadedStyleName;
            }
        }
        return out;
    }

    // The language's look (EditorAppearance: built in, All languages, the language) in the system's theme, one sheet per
    // look and fade strength in use. Shared by every editor, so owned by a holder that is never freed: a control only
    // uses a sheet owned elsewhere (it would adopt an unowned one and free it when it moved on to another).
    const HighlightController::Sheet& HighlightController::currentLook() const
    {
        static newui::Component* const holder = new newui::Component();
        static std::map<std::pair<std::string, int>, Sheet> sheets;   // UI thread only
        const bool dark = newui::UIColorManager::isDarkMode();
        const EditorAppearance appearance = EditorAppearance::fromSettings(Settings::instance());
        const std::pair<std::string, int> key(appearance.signature(language_, dark), fadeStrength_);
        auto found = sheets.find(key);
        if (found == sheets.end()) {
            const EditorAppearance::Resolved look = appearance.resolved(language_, dark);
            newui::TextStyleSheet* sheet = highlightStyleSheet(look, fadeStrength_).release();
            holder->addComponent(sheet);
            found = sheets.emplace(key, Sheet{ sheet, EditorAppearance::semanticStyles(look) }).first;
        }
        return found->second;
    }

    void HighlightController::useSheet()
    {
        const Sheet& look = currentLook();
        control_.setTokenStyles(look.semanticStyles, newui::TextControl::kParserTokens);
        control_.setStyleSheet(look.sheet);
    }

    void HighlightController::setLanguage(const std::string& language)
    {
        if (language != language_) {
            language_ = language;
            refreshTheme();
        }
    }

    void HighlightController::refreshTheme()
    {
        useSheet();
    }

    void HighlightController::setFadeStrength(int percent)
    {
        percent = std::clamp(percent, 0, 100);
        if (percent == fadeStrength_) return;
        fadeStrength_ = percent;
        useSheet();
    }

    void HighlightController::setFadeInactive(bool fade)
    {
        if (fade == fadeInactive_) return;
        fadeInactive_ = fade;
        // The layer as the control has moved it, switched between the two looks.
        std::vector<newui::text::TextStyleRange> ranges = control_.styleLayer(kOverlayLayer);
        for (newui::text::TextStyleRange& range : ranges) {
            if (range.style == kInactiveStyleName || range.style == kInactiveFadedStyleName) {
                range.style = fade ? kInactiveFadedStyleName : kInactiveStyleName;
            }
        }
        control_.setStyleLayer(kOverlayLayer, std::move(ranges));
    }

    void HighlightController::setOccurrenceRanges(std::vector<newui::text::TextStyleRange> ranges)
    {
        ++state_->occurrenceRequest;
        pendingOccurrence_ = nullptr;
        control_.setStyleLayer(kOccurrenceLayer, std::move(ranges));
    }

    void HighlightController::requestOccurrenceRanges(OccurrenceQuery query)
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        if (!loop) {
            setOccurrenceRanges(query(newui::toWideString(control_.text())));
            return;
        }
        ++state_->occurrenceRequest;
        pendingOccurrence_ = std::move(query);
        if (!state_->occurrenceRunning) {
            startOccurrenceQuery(loop);
        }
    }

    void HighlightController::startOccurrenceQuery(newui::RunLoop& loop)
    {
        if (!pendingOccurrence_) {
            return;
        }
        state_->occurrenceRunning = true;
        const std::size_t request = state_->occurrenceRequest;
        const std::size_t generation = state_->generation;
        std::thread([this, state = state_, loop = &loop, query = std::move(pendingOccurrence_),
                     snapshot = control_.model().snapshot(), request, generation]() {
            auto ranges = std::make_shared<std::vector<newui::text::TextStyleRange>>(query(newui::toWideString(snapshot.str())));
            std::lock_guard<std::mutex> lock(state->mutex);   // see postIfAlive() in startPass()
            if (!state->alive) {
                return;
            }
            loop->post([this, state, loop, ranges, request, generation]() {
                state->occurrenceRunning = false;
                if (!state->alive) {
                    return;
                }
                if (request == state->occurrenceRequest && generation == state->generation) {
                    control_.setStyleLayer(kOccurrenceLayer, std::move(*ranges));
                }
                startOccurrenceQuery(*loop);
            });
        }).detach();
        pendingOccurrence_ = nullptr;
    }

    void HighlightController::requestLookup(Lookup lookup, bool evenIfChanged)
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        if (!loop) {
            if (std::function<void()> apply = lookup(newui::toWideString(control_.text()))) {
                apply();
            }
            return;
        }
        const std::size_t generation = state_->generation;
        std::thread([state = state_, loop = &loop, lookup = std::move(lookup), snapshot = control_.model().snapshot(), generation, evenIfChanged]() {
            std::function<void()> apply = lookup(newui::toWideString(snapshot.str()));
            if (!apply) {
                return;
            }
            std::lock_guard<std::mutex> lock(state->mutex);   // see postIfAlive() in startPass()
            if (!state->alive) {
                return;
            }
            loop->post([state, apply = std::move(apply), generation, evenIfChanged]() {
                if (state->alive && (evenIfChanged || generation == state->generation)) {
                    apply();
                }
            });
        }).detach();
    }

    void HighlightController::setTargetRanges(std::vector<newui::text::TextStyleRange> ranges)
    {
        control_.setStyleLayer(kTargetLayer, std::move(ranges));
    }

    void HighlightController::setExtraRanges(std::vector<newui::text::TextStyleRange> ranges)
    {
        control_.setStyleLayer(kExtraLayer, std::move(ranges));
    }
}
