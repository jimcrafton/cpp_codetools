// The completion worker and its pool (CompletionUnit.h), on a real run loop: which parse answers, when the unit is dropped,
// and that a busy diagnostics session doesn't hold it up.

#include "../extension/NativeEditControls/CompletionUnit.h"
#include "../extension/NativeEditControls/CppDiagnostics.h"
#include "../extension/NativeEditControls/Settings.h"

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <future>
#include <thread>

using namespace CodeToolsVsix;

namespace {

namespace fs = std::filesystem;

const std::u16string kText = u"struct Item { int price; };\nint area(int width, int height);\nvoid f(Item item) {\n    item.\n}\n";

class CompletionUnitTest : public ::testing::Test {
protected:
    void SetUp() override {
        thread_ = newui::RunLoop::runThreaded();
        thread_.loop->waitForStart();
    }
    void TearDown() override {
        onLoop([&]() {
            for (const auto& document : documents_) {
                CompletionUnits::instance().drop(document.get());
            }
        });
        CppDocument::setTestHold({});
        thread_.loop->quit();
        thread_.thread.join();
    }

    void onLoop(const std::function<void()>& run) {
        std::promise<void> done;
        thread_.loop->post([&]() { run(); done.set_value(); });
        done.get_future().wait();
    }
    std::shared_ptr<CppDocument> document() {
        documents_.push_back(std::make_shared<CppDocument>());
        return documents_.back();
    }
    // The names after "item."; false when the unit said no, or nothing came within `timeout`.
    bool ask(const std::shared_ptr<CppDocument>& document, std::vector<std::string>& names, std::chrono::seconds timeout) {
        auto answered = std::make_shared<std::promise<std::vector<std::string>>>();
        std::future<std::vector<std::string>> answer = answered->get_future();
        bool taken = false;
        onLoop([&]() {
            taken = CompletionUnits::instance().use(document, *thread_.loop).ask(CompletionQuestion::Names,
                newui::text::PieceTree(kText), kText.find(u"item.") + 5, [answered](CompletionAnswer found) {
                    std::vector<std::string> out;
                    for (const cpptools::Completion& item : found.names) {
                        out.push_back(item.name);
                    }
                    answered->set_value(out);
                });
        });
        if (!taken || answer.wait_for(timeout) != std::future_status::ready) {
            return false;
        }
        names = answer.get();
        return true;
    }
    bool waitReady(const std::shared_ptr<CppDocument>& document) {
        for (int i = 0; i < 600; ++i) {
            bool ready = false;
            onLoop([&]() {
                CompletionUnit* unit = CompletionUnits::instance().find(document.get());
                ready = unit != nullptr && unit->ready();
            });
            if (ready) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return false;
    }
    static bool has(const std::vector<std::string>& names, const char* name) {
        return std::find(names.begin(), names.end(), name) != names.end();
    }

    newui::RunLoop::RunLoopThread thread_;
    std::vector<std::shared_ptr<CppDocument>> documents_;
};

} // namespace

TEST_F(CompletionUnitTest, TheFirstAnswerComesFromTheDocumentsSessionAndTheNextNeedNotWaitForIt) {
    const auto doc = document();
    std::vector<std::string> names;
    ASSERT_TRUE(ask(doc, names, std::chrono::seconds(30)));
    EXPECT_TRUE(has(names, "price"));
    EXPECT_EQ(doc->session().parseCount(), 1u) << "answered there";
    ASSERT_TRUE(waitReady(doc));

    // The session is busy for as long as the hold file exists.
    const fs::path hold = fs::temp_directory_path() / ("codetools_hold_" + std::to_string(::GetTickCount64()));
    std::ofstream(hold) << "held";
    CppDocument::setTestHold(hold);
    names.clear();
    EXPECT_TRUE(ask(doc, names, std::chrono::seconds(10)));
    EXPECT_TRUE(has(names, "price"));
    fs::remove(hold);
}

TEST_F(CompletionUnitTest, OnlyTheLastUsedAreKeptAndUnusedOnesGo) {
    Settings::instance().set(Settings::kCompletionUnits.key, L"2");
    const auto a = document();
    const auto b = document();
    const auto c = document();
    onLoop([&]() {
        CompletionUnits& units = CompletionUnits::instance();
        units.use(a, *thread_.loop);
        units.use(b, *thread_.loop);
        units.use(a, *thread_.loop);
        units.use(c, *thread_.loop);
        EXPECT_EQ(units.count(), 2u);
        EXPECT_NE(units.find(a.get()), nullptr);
        EXPECT_EQ(units.find(b.get()), nullptr) << "the one used longest ago";
        units.drop(a.get());
        EXPECT_EQ(units.count(), 1u);
        units.dropUnused(std::chrono::steady_clock::now() + CompletionUnits::kUnused - std::chrono::minutes(1));
        EXPECT_EQ(units.count(), 1u);
        units.dropUnused(std::chrono::steady_clock::now() + CompletionUnits::kUnused);
        EXPECT_EQ(units.count(), 0u);
    });
    Settings::instance().reset(Settings::kCompletionUnits.key);
}

TEST_F(CompletionUnitTest, ADroppedUnitAnswersNoMoreAndANewOneStartsOver) {
    const auto doc = document();
    auto answered = std::make_shared<std::atomic<bool>>(false);
    onLoop([&]() {
        CompletionUnits::instance().use(doc, *thread_.loop).ask(CompletionQuestion::Names, newui::text::PieceTree(kText), 0,
            [answered](CompletionAnswer) { *answered = true; });
        CompletionUnits::instance().drop(doc.get());
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    onLoop([]() {});
    EXPECT_FALSE(*answered);
    std::vector<std::string> names;
    ASSERT_TRUE(ask(doc, names, std::chrono::seconds(30)));
    EXPECT_TRUE(has(names, "price"));
}
