// HighlightDocument and the HighlightController that runs it: colors, squiggles and folds are those of a pass over the
// whole text, whatever was edited, and the lines on screen come first.

#include "../extension/NativeEditControls/CppHighlight.h"
#include "../extension/NativeEditControls/HighlightController.h"
#include "../extension/NativeEditControls/HighlightDocument.h"

#include <newui/texthistory.h>
#include <newui/utils.h>

#include <objbase.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

using CodeToolsVsix::HighlightController;
using CodeToolsVsix::HighlightDocument;
using CodeToolsVsix::HighlightLexer;
using CodeToolsVsix::HighlightResult;
using newui::text::TextFold;

namespace {

std::vector<TextFold> sorted(std::vector<TextFold> folds) {
    std::sort(folds.begin(), folds.end(), [](const TextFold& a, const TextFold& b) {
        return a.start != b.start ? a.start < b.start : a.length > b.length;
    });
    return folds;
}

// Each character's style and whether it has a squiggle.
using Looks = std::vector<std::string>;

Looks looksOf(const HighlightResult& whole, std::size_t length) {
    Looks looks(length);
    for (const newui::text::TextStyleRange& range : whole.ranges) {
        for (std::size_t i = range.start; i < range.start + range.length && i < length; ++i) {
            looks[i] += range.style == CodeToolsVsix::kProblemStyleName ? "!" : range.style;
        }
    }
    return looks;
}

Looks looksOf(const newui::TextFoldingControl& control) {
    const std::size_t length = control.model().length();
    Looks looks(length);
    for (const newui::text::TextStyleRange& range : control.styleLayer(HighlightController::kLexerLayer)) {
        for (std::size_t i = range.start; i < range.start + range.length; ++i) {
            looks[i] += "!";
        }
    }
    for (std::size_t i = 0; i < length; ++i) {
        looks[i] += control.tokenStyleAt(i);
    }
    return looks;
}

std::u16string randomCpp(std::mt19937& random, std::size_t most) {
    static const char16_t* pieces[] = {
        u"int", u" ", u"\n", u"\n", u"\r\n", u"\r", u"x", u"0x", u"\"", u"'", u"\\\n", u"\\", u"R\"d(", u")d\"", u"/*", u"*/", u"//",
        u"{", u"}", u"{", u"}", u"{\n", u"}\n", u"\n#if A\n", u"\n#else\n", u"\n#endif\n", u"\n#ifdef B {\n", u"\n# elif /* x\n", u"#", u";",
        u"/* a\n b */", u"/*/",
    };
    std::u16string text;
    const std::size_t count = random() % most;
    for (std::size_t i = 0; i < count; ++i) {
        text += pieces[random() % (sizeof(pieces) / sizeof(pieces[0]))];
    }
    return text;
}

template <typename Fn>
void onLoop(newui::RunLoop& loop, Fn fn) {
    std::promise<void> done;
    loop.post([&]() { fn(); done.set_value(); });
    done.get_future().wait();
}

// A control on a run loop of its own, as in the IDE.
class LiveControl {
public:
    LiveControl() : thread_(newui::RunLoop::runThreaded()) {
        // newui's shared drawing resources may be made on that thread and are freed when the program ends: COM must not have
        // gone with it.
        static const HRESULT com = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        (void)com;
        loop().waitForStart();
        onLoop(loop(), [this]() {
            control = std::make_unique<newui::TextFoldingControl>();
            control->setBounds(newui::Rect(0, 0, 400, 200));
            control->setModel(new newui::text::HistoryTextModel());
            control->setFont(newui::Font("Consolas", 14.0f));   // like the editor's: of one width
        });
    }
    ~LiveControl() {
        onLoop(loop(), [this]() { highlight.reset(); control.reset(); });
        loop().quit();
        thread_.thread.join();
    }
    newui::RunLoop& loop() { return *thread_.loop; }
    bool waitFor(const std::function<bool()>& what) {
        for (int i = 0; i < 6000; ++i) {
            bool there = false;
            onLoop(loop(), [&]() { there = what(); });
            if (there) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }

    std::unique_ptr<newui::TextFoldingControl> control;
    std::unique_ptr<HighlightController> highlight;

private:
    newui::RunLoop::RunLoopThread thread_;
};

std::u16string lines(std::size_t count) {
    std::u16string text;
    for (std::size_t i = 0; i < count; ++i) {
        text += u"    int value = call(1, \"two\"); // three\n";
    }
    return text;
}

} // namespace

TEST(HighlightDocument, LooksAsAPassOverTheWholeTextWhateverTheEdits) {
    std::mt19937 random(12);
    struct Language { HighlightLexer lexer; HighlightResult (*whole)(const std::wstring&); };
    const std::vector<Language> languages{ { CodeToolsVsix::cppLexer(), &CodeToolsVsix::analyzeCpp }, { CodeToolsVsix::cppLexer(), &CodeToolsVsix::analyzeCpp },
        { CodeToolsVsix::bobLexer(), &CodeToolsVsix::analyzeBob }, { CodeToolsVsix::cmakeLexer(), &CodeToolsVsix::analyzeCMake },
        { CodeToolsVsix::pythonLexer(), &CodeToolsVsix::analyzePython } };
    for (std::size_t round = 0; round < 120; ++round) {
        SCOPED_TRACE(round);
        const Language& language = languages[round % languages.size()];
        newui::TextFoldingControl control;
        control.setModel(new newui::text::HistoryTextModel());
        HighlightController highlight(control, language.lexer);
        control.setText(randomCpp(random, 80));   // no run loop: each edit is lexed on the spot
        for (int step = 0; step < 12; ++step) {
            const std::size_t length = control.model().length();
            const std::size_t at = random() % (length + 1);
            switch (random() % 4) {
            case 0:
                control.model().remove(newui::text::TextRange(at, random() % 12 < length - at ? random() % 3 : length - at));
                break;
            case 1:
                control.model().undo();
                break;
            default:
                control.model().insert(at, randomCpp(random, 4));
                break;
            }
            const std::wstring text = newui::toWideString(control.model().snapshot().str());
            const HighlightResult whole = language.whole(text);
            ASSERT_EQ(looksOf(control), looksOf(whole, text.size())) << "step " << step;
            std::vector<TextFold> folds = control.folds();
            for (TextFold& fold : folds) {
                fold.collapsed = false;
            }
            ASSERT_TRUE(folds == sorted(whole.folds)) << "step " << step;
        }
    }
}

TEST(HighlightDocument, TheSameWhileEditsOvertakeTheWorker) {
    LiveControl live;
    std::mt19937 random(5);
    std::atomic<int> settled{ 0 };
    onLoop(live.loop(), [&]() {
        live.highlight = std::make_unique<HighlightController>(*live.control, CodeToolsVsix::cppLexer());
        live.highlight->setOnApplied([&settled](HighlightResult&) { ++settled; });
        live.control->setText(lines(4000));
    });
    for (int round = 0; round < 4; ++round) {
        for (int i = 0; i < 40; ++i) {
            onLoop(live.loop(), [&]() {
                newui::text::TextModel& model = live.control->model();
                const std::size_t at = random() % model.length();
                if (random() % 3 == 0) {
                    model.remove(newui::text::TextRange(at, 1 + random() % 60));
                } else {
                    model.insert(at, randomCpp(random, 4));
                }
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(random() % 6));
        }
        int before = 0;
        onLoop(live.loop(), [&]() { before = settled; live.control->model().insert(0, u"\n"); });
        ASSERT_TRUE(live.waitFor([&]() { return settled > before; }));
        onLoop(live.loop(), [&]() {
            const std::wstring text = newui::toWideString(live.control->model().snapshot().str());
            const HighlightResult whole = CodeToolsVsix::analyzeCpp(text);
            EXPECT_TRUE(looksOf(*live.control) == looksOf(whole, text.size())) << "round " << round;
            std::vector<TextFold> folds = live.control->folds();
            EXPECT_TRUE(folds == sorted(whole.folds)) << "round " << round;
        });
    }
}

TEST(HighlightDocument, TheLinesOnScreenAreColoredBeforeTheRest) {
    LiveControl live;
    const std::u16string text = lines(200000);
    std::size_t offset = 0;
    onLoop(live.loop(), [&]() {
        live.control->setText(text);
        live.control->controller().ensureLayoutUpToDate();
        live.control->controller().setScrollOffsetY(live.control->controller().contentHeight() * 0.75f);
        offset = live.control->controller().visibleText(200.0f).start() + 4;
        live.highlight = std::make_unique<HighlightController>(*live.control, CodeToolsVsix::cppLexer());
        live.highlight->rerun();
    });
    bool restToo = true;
    ASSERT_TRUE(live.waitFor([&]() {
        const bool there = live.control->tokenStyleAt(offset) == "keyword";
        restToo = !live.control->tokenStyleAt(text.size() - 4).empty();
        return there;
    }));
    EXPECT_FALSE(restToo) << "the end was as quick";
    EXPECT_TRUE(live.waitFor([&]() { return live.control->tokenStyleAt(text.size() - 4) == "comment"; }));
}

TEST(HighlightDocument, ACommentOpenedAtTheTopReachesTheEndWhileTypingGoesOn) {
    LiveControl live;
    const std::u16string text = lines(200000);
    std::atomic<int> settled{ 0 };
    onLoop(live.loop(), [&]() {
        live.highlight = std::make_unique<HighlightController>(*live.control, CodeToolsVsix::cppLexer());
        live.highlight->setOnApplied([&settled](HighlightResult&) { ++settled; });
        live.control->setText(text);
    });
    ASSERT_TRUE(live.waitFor([&]() { return settled > 0; }));
    const auto styleBeforeEnd = [&]() { return live.control->tokenStyleAt(live.control->model().length() - 30); };
    std::string last;
    onLoop(live.loop(), [&]() {
        live.control->controller().ensureLayoutUpToDate();
        last = styleBeforeEnd();
        live.control->model().insert(0, u"/*");
    });
    EXPECT_NE(last, "comment");
    // Letters all the while, and never a pause for it to settle in.
    bool reached = false;
    double longest = 0.0;
    for (int i = 0; i < 2000 && !reached; ++i) {
        const auto start = std::chrono::steady_clock::now();
        onLoop(live.loop(), [&]() {
            live.control->model().insert(2 + static_cast<std::size_t>(i), u"x");
            live.control->controller().ensureLayoutUpToDate();
            reached = styleBeforeEnd() == "comment";
        });
        const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        longest = took > longest ? took : longest;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(reached);
    std::printf("the longest wait for a letter: %.1f ms\n", longest);
#ifdef NDEBUG
    EXPECT_LT(longest, 50.0);
#endif
}

TEST(HighlightDocument, AJumpToLinesWhoseColorsWaitColorsThemNext) {
    LiveControl live;
    std::atomic<int> settled{ 0 };
    onLoop(live.loop(), [&]() {
        live.highlight = std::make_unique<HighlightController>(*live.control, CodeToolsVsix::cppLexer());
        live.highlight->setOnApplied([&settled](HighlightResult&) { ++settled; });
        live.control->setText(lines(200000));
        live.control->controller().ensureLayoutUpToDate();
    });
    ASSERT_TRUE(live.waitFor([&]() { return settled > 0; }));
    const int before = settled;
    std::size_t offset = 0;
    onLoop(live.loop(), [&]() {
        live.control->model().insert(0, u"/*");
        live.control->controller().ensureLayoutUpToDate();
        live.control->controller().setScrollOffsetY(live.control->controller().contentHeight() * 0.9f);
        offset = live.control->controller().visibleText(200.0f).start() + 4;
    });
    ASSERT_TRUE(live.waitFor([&]() { return live.control->tokenStyleAt(offset) == "comment"; }));
    bool allThere = true;
    onLoop(live.loop(), [&]() { allThere = settled > before; });
    EXPECT_FALSE(allThere) << "it waited for the whole file";
    EXPECT_TRUE(live.waitFor([&]() { return settled > before; }));
}

TEST(HighlightDocument, AnotherLanguageOrNoneTakesTheColorsAway) {
    newui::TextFoldingControl control;
    control.setModel(new newui::text::HistoryTextModel());
    HighlightController highlight(control, CodeToolsVsix::cppLexer());
    control.setText(u"int a() {\n}\n// b\n");
    EXPECT_EQ(control.tokenStyleAt(0), "keyword");
    EXPECT_EQ(control.folds().size(), 1u);
    highlight.setLexer(CodeToolsVsix::cppLexer());
    EXPECT_EQ(control.tokenStyleAt(0), "keyword") << "the same one: kept";
    highlight.clearAnalyzer();
    EXPECT_TRUE(control.tokens().empty());
    EXPECT_TRUE(control.folds().empty());
    EXPECT_TRUE(control.fontRuns().empty()) << "the comment's italics";
    control.model().insert(0, u"x");
    EXPECT_TRUE(control.tokens().empty());
    highlight.setLexer(CodeToolsVsix::pythonLexer());
    control.setText(u"def f\n");
    EXPECT_EQ(control.tokenStyleAt(4), "propertyName");
}
