// The Claude panel's conversations kept per folder (docs/ide-claude-panel-plan.md C-5): the store's files, titles,
// and the conversation's blocks saved and shown again.
#include <claudepanel/conversation.h>
#include <claudepanel/conversation_store.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <filesystem>
#include <fstream>

using claudepanel::ConversationStore;
using claudepanel::StoredConversation;

namespace {

namespace fs = std::filesystem;

class ClaudeStore : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() / ("claude_store_" + std::to_string(::GetTickCount64())) / "conversations";
        fs::create_directories(dir_);
    }
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(dir_.parent_path(), ignored);
    }

    static StoredConversation sample(const std::string& id, std::time_t updated) {
        StoredConversation c;
        c.id = id;
        c.title = "Why does \"main\" fail? \xC3\xA9";
        c.created = 1765000000;
        c.updated = updated;
        c.sessionId = "0f8fad5b-d9cb-469f-a165-70867728950e";
        c.model = "sonnet";
        c.usage.turns = 2;
        c.usage.input = 1200;
        c.usage.output = 340;
        c.usage.cacheRead = 50000;
        c.usage.cacheCreation = 800;
        c.usage.costUsd = 0.0123;
        c.blocksJson = R"([{"k":"user","source":"hi"}])";
        return c;
    }

    fs::path dir_;
    ConversationStore store_{dir_, "d:/code/project"};
};

} // namespace

TEST_F(ClaudeStore, ASavedConversationLoadsBackTheSame) {
    store_ = ConversationStore(dir_, "d:/code/project");
    std::string error;
    ASSERT_TRUE(store_.save(sample("00ab", 1765000100), error)) << error;
    const auto loaded = store_.load("00ab", error);
    ASSERT_TRUE(loaded) << error;
    EXPECT_EQ(loaded->title, "Why does \"main\" fail? \xC3\xA9");
    EXPECT_EQ(loaded->folder, "d:/code/project");
    EXPECT_EQ(loaded->created, 1765000000);
    EXPECT_EQ(loaded->updated, 1765000100);
    EXPECT_EQ(loaded->sessionId, "0f8fad5b-d9cb-469f-a165-70867728950e");
    EXPECT_EQ(loaded->model, "sonnet");
    EXPECT_EQ(loaded->usage.turns, 2);
    EXPECT_EQ(loaded->usage.input, 1200);
    EXPECT_EQ(loaded->usage.output, 340);
    EXPECT_EQ(loaded->usage.cacheRead, 50000);
    EXPECT_EQ(loaded->usage.cacheCreation, 800);
    EXPECT_DOUBLE_EQ(loaded->usage.costUsd, 0.0123);
    EXPECT_EQ(loaded->blocksJson, R"([{"k":"user","source":"hi"}])");
    EXPECT_EQ(loaded->usage.text(), "2 turns, 52.0k in, 340 out");
    EXPECT_FALSE(fs::exists(dir_ / "00ab.json.tmp"));
}

// Two saved within one second: the milliseconds order them, whatever their ids; a file without them uses `updated`.
TEST_F(ClaudeStore, TheMillisecondsOrderSavesWithinOneSecond) {
    store_ = ConversationStore(dir_, "d:/code/project");
    std::string error;
    StoredConversation older = sample("ff01", 1765000100);
    older.updatedMs = 1765000100200;
    StoredConversation newer = sample("0001", 1765000100);
    newer.updatedMs = 1765000100700;
    StoredConversation old = sample("aa00", 1765000099);   // as a file from before updatedMs
    ASSERT_TRUE(store_.save(older, error)) << error;
    ASSERT_TRUE(store_.save(newer, error)) << error;
    ASSERT_TRUE(store_.save(old, error)) << error;
    std::vector<std::string> notes;
    const std::vector<StoredConversation> all = store_.list(notes);
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[0].id, "0001");
    EXPECT_EQ(all[1].id, "ff01");
    EXPECT_EQ(all[2].id, "aa00");
    EXPECT_EQ(all[0].updatedMs, 1765000100700);
}

TEST_F(ClaudeStore, TheListIsNewestFirstAndSkipsACorruptFileWithANote) {
    store_ = ConversationStore(dir_, "d:/code/project");
    std::string error;
    ASSERT_TRUE(store_.save(sample("01", 100), error));
    ASSERT_TRUE(store_.save(sample("02", 300), error));
    ASSERT_TRUE(store_.save(sample("03", 200), error));
    std::ofstream(dir_ / "04.json", std::ios::binary) << "{ \"version\": 1, \"id\": \"04\", broken";
    std::ofstream(dir_ / "notes.txt", std::ios::binary) << "not ours";
    std::vector<std::string> notes;
    const auto all = store_.list(notes);
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[0].id, "02");
    EXPECT_EQ(all[1].id, "03");
    EXPECT_EQ(all[2].id, "01");
    ASSERT_EQ(notes.size(), 1u);
    EXPECT_NE(notes[0].find("04.json"), std::string::npos) << notes[0];
}

TEST_F(ClaudeStore, AnotherFoldersFileIsNotUsed) {
    std::string error;
    ConversationStore other(dir_, "d:/code/elsewhere");
    ASSERT_TRUE(other.save(sample("0a", 100), error));
    store_ = ConversationStore(dir_, "d:/code/project");
    std::vector<std::string> notes;
    EXPECT_TRUE(store_.list(notes).empty());
    ASSERT_EQ(notes.size(), 1u);
    EXPECT_NE(notes[0].find("another folder"), std::string::npos) << notes[0];
    EXPECT_FALSE(store_.load("0a", error));
}

TEST_F(ClaudeStore, AnIdThatIsNotHexNeverNamesAFile) {
    store_ = ConversationStore(dir_, "d:/code/project");
    std::string error;
    EXPECT_FALSE(store_.save(sample("..\\x", 1), error));
    EXPECT_FALSE(store_.load("../x", error));
    EXPECT_FALSE(store_.remove("../x"));
    ASSERT_TRUE(store_.save(sample("0b", 1), error));
    EXPECT_TRUE(store_.remove("0b"));
    EXPECT_FALSE(fs::exists(dir_ / "0b.json"));
}

TEST(ClaudeStoreTitle, IsTheFirstLineCutTo60Characters) {
    EXPECT_EQ(ConversationStore::title("  Fix the build\nmore detail"), "Fix the build");
    EXPECT_EQ(ConversationStore::title(std::string(70, 'x')), std::string(60, 'x'));
    std::string accents;
    for (int i = 0; i < 70; ++i) {
        accents += "\xC3\xA9";
    }
    const std::string cut = ConversationStore::title(accents);
    EXPECT_EQ(cut.size(), 120u) << "60 characters of two bytes";
    EXPECT_EQ(ConversationStore::title(""), "");
}

TEST(ClaudeConversationJson, TheBlocksComeBackAsTheyWereShownWithRowsCollapsed) {
    claudepanel::Conversation cv;
    cv.addUser("Why?");
    cv.addContext("main.cpp:3", "<ide-context>x</ide-context>");
    cv.appendAssistant("Because **this**.");
    cv.toolStarted("t1", "Read", R"({"file_path":"C:\\x\\a.h"})");
    cv.toolFinished("t1", "line one", false, 0.4);
    cv.addFileChange("C:\\x\\a.h", L"a\nb\n", L"a\nB\n");
    cv.endReply();
    cv.addNote("stopped");
    cv.click(cv.text().find(L"Context") + 1);   // expanded now; comes back collapsed
    const std::wstring collapsedText = [&]() {
        claudepanel::Conversation fresh;
        EXPECT_TRUE(fresh.fromJson(cv.toJson()));
        return fresh.text();
    }();
    cv.click(cv.text().find(L"Context") + 1);
    EXPECT_EQ(collapsedText, cv.text());

    claudepanel::Conversation broken;
    broken.addUser("kept");
    EXPECT_FALSE(broken.fromJson("{not an array"));
    EXPECT_FALSE(broken.fromJson(R"([{"k":"mystery"}])"));
    EXPECT_NE(broken.text().find(L"kept"), std::wstring::npos) << "a failed restore changes nothing";
    EXPECT_NE(cv.transcript(1000).find("User: Why?\n\nClaude: Because **this**."), std::string::npos) << cv.transcript(1000);
}
