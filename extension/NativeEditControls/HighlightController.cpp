#include "HighlightController.h"

#include "Settings.h"

#include <newui/fontmanager.h>
#include <newui/uicolormanager.h>
#include <newui/viewstyle.h>
#include <newui/utils.h>

#include <algorithm>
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
        for (newui::RunLoop::TimerHandle& timer : timers_) {
            if (timer != newui::RunLoop::kInvalidTimerHandle) {
                loop_->cancelDelayed(timer);
            }
        }
    }

    void HighlightController::setOverlayAnalyzer(OverlayAnalyzer analyzer, std::chrono::milliseconds delay)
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
        if (!control_.styleLayer(kOverlayLayer).empty()) {
            control_.setStyleLayer(kOverlayLayer, {});
        }
    }

    void HighlightController::clearAnalyzer()
    {
        analyzer_ = nullptr;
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
        newui::RunLoop& loop = newui::RunLoop::current();
        if (!loop) {
            refresh();
            return;
        }
        for (int pass = 0; pass < kPasses; ++pass) {
            if (hasPass(pass)) {
                schedule(pass, loop);
            }
        }
    }

    bool HighlightController::hasPass(int pass) const
    {
        return pass == kColorPass ? analyzer_ != nullptr : overlayAnalyzer_ != nullptr;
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
        if (analyzer_) {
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
            HighlightOverlay overlay = overlayAnalyzer_(text);
            std::vector<newui::text::TextStyleRange> ranges = withInactiveLook(overlay.ranges, fadeInactive_);
            applyOverlay(std::move(overlay), std::move(ranges), {}, nullptr, fadeInactive_);
        }
    }

    void HighlightController::startPass(int pass, newui::RunLoop& loop)
    {
        if (!hasPass(pass)) {
            return;   // taken away since it was scheduled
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
        const std::size_t generation = state_->generation;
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
            std::thread([this, finish, postIfAlive, analyzer = overlayAnalyzer_, snapshot, sheet, fade = fadeInactive_]() {
                struct Done { HighlightOverlay overlay; std::vector<newui::text::TextStyleRange> ranges; newui::text::ExpandedStyleLayer expanded; };
                auto done = std::make_shared<Done>();
                done->overlay = analyzer(newui::toWideString(snapshot.str()));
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
        newui::TextStyleSheet* sheet = currentSheet();

        if (control_.styleSheet() != sheet) {
            control_.setStyleSheet(sheet);
        }

        // The overlay layer is for an older text, maybe, but the control has moved it along with the edits.
        control_.setStyleLayer(kColorsLayer, std::move(result.ranges), std::move(expanded), expandedWith);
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
    newui::TextStyleSheet* HighlightController::currentSheet() const
    {
        static newui::Component* const holder = new newui::Component();
        static std::map<std::pair<std::string, int>, newui::TextStyleSheet*> sheets;   // UI thread only
        const bool dark = newui::UIColorManager::isDarkMode();
        const EditorAppearance appearance = EditorAppearance::fromSettings(Settings::instance());
        const std::pair<std::string, int> key(appearance.signature(language_, dark), fadeStrength_);
        auto found = sheets.find(key);
        if (found == sheets.end()) {
            newui::TextStyleSheet* sheet = highlightStyleSheet(appearance.resolved(language_, dark), fadeStrength_).release();
            holder->addComponent(sheet);
            found = sheets.emplace(key, sheet).first;
        }
        return found->second;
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
        control_.setStyleSheet(currentSheet());
    }

    void HighlightController::setFadeStrength(int percent)
    {
        percent = std::clamp(percent, 0, 100);
        if (percent == fadeStrength_) return;
        fadeStrength_ = percent;
        control_.setStyleSheet(currentSheet());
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
