// Conversation: the Claude panel's text, from prompts, streamed markdown replies, notes and tool rows.

#include <claudepanel/conversation.h>

#include <newui/markdown.h>

#include <gtest/gtest.h>

#include <string>

namespace {

class ClaudeConversation : public ::testing::Test {
protected:
    using Cv = claudepanel::Conversation;

    static const char* codeStyle(lex::StyleId style) {
        return style == lex::StyleId::Keyword ? "kw" : nullptr;
    }

    // The text under each range of `style`, in order.
    static std::vector<std::wstring> styled(const Cv& cv, const char* style) {
        std::vector<std::wstring> out;
        for (const newui::text::TextStyleRange& r : cv.ranges()) {
            if (r.style == style) {
                out.push_back(cv.text().substr(r.start, r.length));
            }
        }
        return out;
    }

    static std::wstring row(const std::wstring& text) {
        return std::wstring(1, Cv::kCollapsed) + L" " + text;
    }

    Cv cv{&ClaudeConversation::codeStyle};
};

} // namespace

TEST_F(ClaudeConversation, APromptAndAStreamedReplyRenderTheMarkdown) {
    EXPECT_EQ(cv.addUser("hi **there**"), 0u);
    const std::size_t replyStart = cv.text().size();
    EXPECT_EQ(cv.appendAssistant("Hello **wor"), replyStart);
    EXPECT_EQ(cv.text(), L"You:\nhi **there**\n\nClaude:\nHello **wor\n");   // prompts are not markdown
    EXPECT_EQ(cv.appendAssistant("ld**"), replyStart);
    EXPECT_EQ(cv.text(), L"You:\nhi **there**\n\nClaude:\nHello world\n");
    EXPECT_EQ(styled(cv, newui::Markdown::kBoldStyle), (std::vector<std::wstring>{L"world"}));
    EXPECT_EQ(styled(cv, Cv::kUserHeaderStyle), (std::vector<std::wstring>{L"You:"}));
    EXPECT_EQ(styled(cv, Cv::kClaudeHeaderStyle), (std::vector<std::wstring>{L"Claude:"}));
    EXPECT_EQ(cv.endReply(), cv.text().size());
    cv.appendAssistant("Next");
    EXPECT_EQ(styled(cv, Cv::kClaudeHeaderStyle).size(), 2u) << "a reply after endReply is a new one";
}

TEST_F(ClaudeConversation, AToolRowSitsBetweenTwoPartsOfAReplyAndShowsItsEnd) {
    cv.appendAssistant("Let me look.");
    const std::size_t rowStart = cv.text().size();
    EXPECT_EQ(cv.toolStarted("t1", "mcp__codetools__read_document", R"({"path":"D:/p/src/Foo.cpp","line":12})"), rowStart);
    EXPECT_EQ(cv.text().substr(rowStart), row(L"Read Foo.cpp:12 ") + Cv::kRunning + L"\n");
    cv.appendAssistant("Found it.");
    EXPECT_EQ(styled(cv, Cv::kClaudeHeaderStyle).size(), 1u) << "text after a tool row goes on under the same header";
    EXPECT_EQ(cv.text().substr(cv.text().find(L"Found")), L"Found it.\n");

    EXPECT_EQ(cv.toolFinished("t1", "int main() {}", false), rowStart);
    EXPECT_EQ(cv.text().substr(rowStart, cv.text().find(L'\n', rowStart) - rowStart), row(L"Read Foo.cpp:12"));
    EXPECT_EQ(styled(cv, Cv::kFileLinkStyle), (std::vector<std::wstring>{L"Foo.cpp"}));
    EXPECT_EQ(cv.toolFinished("t1", "again", false), cv.text().size()) << "a finished row is not finished twice";
    EXPECT_EQ(cv.toolFinished("nope", "x", false), cv.text().size());
    EXPECT_EQ(cv.toolRowCount(), 1u);
}

TEST_F(ClaudeConversation, ClickingTheRowExpandsItAndTheFileNameOpensIt) {
    cv.toolStarted("t1", "Read", R"({"file_path":"C:\\x\\a.h"})");
    cv.toolFinished("t1", "line one\nline two", false);
    const std::size_t name = cv.text().find(L"a.h");

    const Cv::Click open = cv.click(name + 1);
    EXPECT_EQ(open.kind, Cv::Click::Kind::OpenFile);
    EXPECT_EQ(open.target, "C:\\x\\a.h");
    EXPECT_EQ(open.line, 0);

    const Cv::Click expand = cv.click(0);
    EXPECT_EQ(expand.kind, Cv::Click::Kind::Toggled);
    EXPECT_EQ(expand.changedFrom, 0u);
    EXPECT_EQ(cv.text()[0], Cv::kExpanded);
    EXPECT_NE(cv.text().find(LR"(    input: {"file_path":"C:\\x\\a.h"})"), std::wstring::npos) << cv.text();
    EXPECT_NE(cv.text().find(L"    result: line one\n            line two\n"), std::wstring::npos) << cv.text();
    EXPECT_EQ(styled(cv, Cv::kToolDetailStyle).size(), 1u);

    EXPECT_EQ(cv.click(cv.text().find(L"result")).kind, Cv::Click::Kind::None) << "the details do not toggle";
    EXPECT_EQ(cv.click(3).kind, Cv::Click::Kind::Toggled);
    EXPECT_EQ(cv.text(), row(L"Read a.h") + L"\n");
}

TEST_F(ClaudeConversation, ExpandingARowEarlierKeepsWhatFollows) {
    cv.toolStarted("t1", "mcp__codetools__build", "{}");
    cv.toolFinished("t1", "ok", false);
    cv.appendAssistant("Built.");
    cv.addUser("thanks");
    const std::wstring after = cv.text().substr(cv.text().find(L"Built."));
    cv.click(0);
    EXPECT_EQ(cv.text().substr(cv.text().find(L"Built.")), after);
    EXPECT_EQ(styled(cv, Cv::kUserHeaderStyle), (std::vector<std::wstring>{L"You:"}));
    EXPECT_EQ(styled(cv, newui::Markdown::kBoldStyle).size(), 0u);
}

TEST_F(ClaudeConversation, ATurnThatStartsWithAToolStillHeadsItsText) {
    cv.addUser("go");
    cv.toolStarted("t1", "Glob", R"({"pattern":"*.h"})");
    cv.appendAssistant("Two headers.");
    cv.toolStarted("t2", "Glob", R"({"pattern":"*.cpp"})");
    cv.appendAssistant("More.");
    EXPECT_EQ(styled(cv, Cv::kClaudeHeaderStyle).size(), 1u);
    EXPECT_NE(cv.text().find(L"Claude:\nTwo headers.\n"), std::wstring::npos) << cv.text();
}

TEST_F(ClaudeConversation, AFailedToolSaysSo) {
    cv.toolStarted("t1", "mcp__codetools__edit_document", R"({"path":"b.cpp"})");
    cv.toolFinished("t1", "no such text", true);
    const std::wstring failed = row(L"Edited b.cpp  ") + Cv::kDot + L" failed";
    EXPECT_EQ(cv.text(), failed + L"\n");
    EXPECT_EQ(styled(cv, Cv::kToolFailedStyle), (std::vector<std::wstring>{failed}));
    EXPECT_TRUE(styled(cv, Cv::kToolStyle).empty());
}

TEST_F(ClaudeConversation, ARowShowsHowLongItRanAndADenialIsNotAFailure) {
    cv.toolStarted("t1", "mcp__codetools__build_run", "{}");
    cv.toolFinished("t1", "ok", false, 12.4);
    EXPECT_EQ(cv.text(), row(L"build_run  ") + Cv::kDot + L" 12 s\n");

    cv.toolStarted("t2", "Read", R"({"file_path":"C:/x/a.h"})");
    cv.toolStarted("t3", "Read", R"({"file_path":"C:/x/b.h"})");
    cv.toolDenied("Read");   // the newest running Read
    cv.toolFinished("t3", "The user denied this.", true, 0.01);
    cv.toolFinished("t2", "text", true, 0.26);
    const std::wstring text = cv.text();
    EXPECT_NE(text.find(row(L"Read b.h  ") + Cv::kDot + L" denied\n"), std::wstring::npos) << text;
    EXPECT_NE(text.find(row(L"Read a.h  ") + Cv::kDot + L" failed  " + Cv::kDot + L" 0.3 s\n"), std::wstring::npos) << text;
    EXPECT_EQ(styled(cv, Cv::kToolFailedStyle).size(), 1u) << "a denial is the user's choice, not an error";
}

TEST_F(ClaudeConversation, Durations) {
    EXPECT_EQ(Cv::durationText(0.04), L"0.0 s");
    EXPECT_EQ(Cv::durationText(9.94), L"9.9 s");
    EXPECT_EQ(Cv::durationText(42.4), L"42 s");
    EXPECT_EQ(Cv::durationText(125.0), L"2 min 5 s");
}

TEST_F(ClaudeConversation, ToolSummaries) {
    std::string file;
    int line = 0;
    EXPECT_EQ(Cv::toolSummary("Grep", R"({"pattern":"TODO","path":"D:/p/src"})", file, line), "Searched for \"TODO\" in src");
    EXPECT_EQ(Cv::toolSummary("Glob", R"({"pattern":"**/*.h"})", file, line), "Listed \"**/*.h\"");
    EXPECT_TRUE(file.empty());
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__ide_status", "{}", file, line), "ide_status");
    EXPECT_EQ(Cv::toolSummary("mcp__other__thing", R"({"a":1})", file, line), R"(thing {"a":1})");
    const std::string longArgs = Cv::toolSummary("run_command", R"({"id":")" + std::string(200, 'x') + R"("})", file, line);
    EXPECT_LE(longArgs.size(), std::string("run_command ").size() + Cv::kMaxInputSummaryChars + 3);
    EXPECT_EQ(Cv::toolSummary("read_document", "not json", file, line), "read_document not json");
    // C-6: the Designer's tools read as what they did.
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__designer_edit",
                              R"({"description":"x","operations":[{"op":"add","class":"Button","name":"okButton","parent":"buttonPanel"},)"
                              R"({"op":"set","component":"okButton","properties":{"text":"OK"}}]})", file, line),
              "Added Button okButton to buttonPanel; Set text on okButton");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__designer_wire",
                              R"({"component":"okButton","delegate":"onClick","handler":"onOkClick"})", file, line),
              "Wired okButton.onClick to onOkClick");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__designer_edit",
                              R"({"operations":[{"op":"arrange","components":["a","b","c"],"kind":"align","option":"left"}]})", file, line),
              "Aligned a, b and c left");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__designer_state", "{}", file, line), "Read the design");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__designer_classes", R"({"class":"Button"})", file, line), "Looked up Button");
    // CL-5: the class tools.
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__class_info", R"({"class":"geo::Shape"})", file, line), "Read class geo::Shape");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__class_find", R"({"filter":"shape"})", file, line), "Found classes matching \"shape\"");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__find_references", R"({"path":"C:\\a\\geo.h","line":4,"column":9})", file, line),
              "Found the uses of the symbol at geo.h:4");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__workspace_symbols", R"({"query":"cmpUnit"})", file, line), "Looked for the symbol cmpUnit");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__search_files", R"({"text":"area","files":"*.h"})", file, line),
              "Searched the files for \"area\" in *.h");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__rename_symbol", R"({"path":"C:\\a\\geo.h","name":"area","newName":"size"})", file, line),
              "Renamed area to size");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__git_status", "{}", file, line), "Read git's status");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__git_diff", R"({"path":"C:\\a\\geo.h","staged":true})", file, line), "Read the staged changes of geo.h");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__git_commit", R"({"message":"Fix it\n\nMore"})", file, line), "Committed: Fix it");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__class_relations", R"({"class":"Canvas"})", file, line), "Read the relations of Canvas");
    EXPECT_EQ(Cv::toolSummary("mcp__codetools__class_edit",
                              R"({"operations":[{"op":"rename","class":"Shape","member":"area","name":"surfaceArea"}]})", file, line),
              "Renamed Shape::area to surfaceArea");
}

// A class_edit row says what its answer says it did, once it is done: the sidecar passes the answer on as content blocks.
TEST_F(ClaudeConversation, AClassEditRowTakesItsAnswersWords) {
    const std::size_t rowStart = cv.text().size();
    cv.toolStarted("c1", "mcp__codetools__class_edit",
                   R"({"operations":[{"op":"add_relationship","class":"Canvas","to":"Shape","choice":"has-many-owned"}]})");
    EXPECT_EQ(cv.text().substr(rowStart), row(L"Added a field for Shape to Canvas ") + Cv::kRunning + L"\n");
    const std::string answer = R"({"ok":true,"summary":"Added field shapes_ (has many Shape, owned) to Canvas","files":[]})";
    std::string blocks = R"([{"type": "text", "text": ")";
    for (char c : answer) {
        blocks += c == '"' ? std::string("\\\"") : std::string(1, c);
    }
    blocks += R"("}])";
    cv.toolFinished("c1", blocks, false);
    EXPECT_EQ(cv.text().substr(rowStart, cv.text().find(L'\n', rowStart) - rowStart), row(L"Added field shapes_ (has many Shape, owned) to Canvas"));
    // Cut short (the sidecar keeps 2000 characters), the words are still found.
    cv.toolStarted("c2", "mcp__codetools__class_edit", R"({"operations":[{"op":"rename","class":"Shape","member":"area","name":"surfaceArea"}]})");
    const std::size_t second = cv.text().rfind(Cv::kCollapsed);
    cv.toolFinished("c2", R"([{"type": "text", "text": "{\"ok\":true,\"summary\":\"Renamed Shape::area to surfaceArea (5 files)\",\"undo\":\"Cla... (3000 chars))", false);
    EXPECT_EQ(cv.text().substr(second, cv.text().find(L'\n', second) - second), row(L"Renamed Shape::area to surfaceArea (5 files)"));
}

TEST_F(ClaudeConversation, CodeBlocksAreHighlightedForKnownLanguages) {
    cv.appendAssistant("```cpp\nint x = 1;\n```\n```text\nint y;\n```");
    EXPECT_EQ(styled(cv, "kw"), (std::vector<std::wstring>{L"int"})) << "only the cpp block is lexed";
    EXPECT_EQ(styled(cv, newui::Markdown::kCodeBlockStyle).size(), 2u);
}

TEST_F(ClaudeConversation, ALinkInAReplyOpens) {
    cv.appendAssistant("See https://example.com/x now");
    const Cv::Click c = cv.click(cv.text().find(L"example"));
    EXPECT_EQ(c.kind, Cv::Click::Kind::OpenUrl);
    EXPECT_EQ(c.target, "https://example.com/x");
    EXPECT_EQ(cv.click(cv.text().find(L"now")).kind, Cv::Click::Kind::None);
}

TEST_F(ClaudeConversation, NotesAndClear) {
    cv.addUser("go");
    cv.addNote("stopped");
    EXPECT_EQ(cv.text(), L"You:\ngo\n  [stopped]\n");
    EXPECT_EQ(styled(cv, Cv::kNoteStyle), (std::vector<std::wstring>{L"  [stopped]"}));
    cv.clear();
    EXPECT_TRUE(cv.text().empty());
    EXPECT_TRUE(cv.ranges().empty());
    EXPECT_EQ(cv.click(0).kind, Cv::Click::Kind::None);
    EXPECT_EQ(cv.addUser("again"), 0u);
    EXPECT_EQ(cv.text(), L"You:\nagain\n");
}

TEST_F(ClaudeConversation, AChangedFileRowExpandsToItsDiffAndOpensAtTheFirstChange) {
    cv.addFileChange("C:/p/src/a.cpp", L"one\ntwo\nthree\n", L"one\nTWO\nthree\nfour\n");
    const std::wstring header = row(L"Changed a.cpp  ") + Cv::kDot + L" +2 -1";
    EXPECT_EQ(cv.text(), header + L"\n");

    const Cv::Click open = cv.click(header.find(L"a.cpp") + 1);
    EXPECT_EQ(open.kind, Cv::Click::Kind::OpenFile);
    EXPECT_EQ(open.target, "C:/p/src/a.cpp");
    EXPECT_EQ(open.line, 2);

    EXPECT_EQ(cv.click(0).kind, Cv::Click::Kind::Toggled);
    const std::wstring expanded = std::wstring(1, Cv::kExpanded) + L" Changed a.cpp  " + Cv::kDot + L" +2 -1\n"
                                  L"    one\n  - two\n  + TWO\n    three\n  + four\n";
    EXPECT_EQ(cv.text(), expanded);
    EXPECT_EQ(styled(cv, Cv::kDiffRemovedStyle), (std::vector<std::wstring>{L"  - two\n"}));
    EXPECT_EQ(styled(cv, Cv::kDiffAddedStyle), (std::vector<std::wstring>{L"  + TWO\n", L"  + four\n"}));
    EXPECT_EQ(styled(cv, Cv::kDiffSameStyle).size(), 2u);
}

TEST_F(ClaudeConversation, ALongDiffFoldsUnchangedLinesAndStopsAtTheLimit) {
    std::wstring before;
    for (int i = 1; i <= 30; ++i) {
        before += L"line" + std::to_wstring(i) + L"\n";
    }
    std::wstring after = before;
    after.replace(after.find(L"line15\n"), 6, L"LINE15");
    cv.addFileChange("b.h", before, after);
    cv.click(0);
    EXPECT_EQ(styled(cv, Cv::kDiffGapStyle),
              (std::vector<std::wstring>{L"    ... 11 unchanged, then line 12\n", L"    ... 12 unchanged, then line 31\n"}));

    std::wstring big;
    std::wstring changed;
    for (std::size_t i = 0; i < Cv::kMaxDiffLines; ++i) {
        big += L"a" + std::to_wstring(i) + L"\n";
        changed += L"b" + std::to_wstring(i) + L"\n";
    }
    cv.clear();
    cv.addFileChange("c.h", big, changed);
    cv.click(0);
    EXPECT_EQ(styled(cv, Cv::kDiffGapStyle), (std::vector<std::wstring>{L"    ... " + std::to_wstring(Cv::kMaxDiffLines) + L" more lines\n"}));
}

TEST_F(ClaudeConversation, TheContextRowIsCollapsedAndExpandsToWhatWasSent) {
    cv.addUser("Why?");
    const std::size_t at = cv.addContext("main.cpp:3, 1 problem", "<ide-context>\nline\n</ide-context>");
    EXPECT_EQ(cv.text(), L"You:\nWhy?\n" + row(L"Context: main.cpp:3, 1 problem") + L"\n");
    EXPECT_EQ(cv.click(at + 2).kind, Cv::Click::Kind::Toggled);
    EXPECT_EQ(cv.text().substr(at), std::wstring(1, Cv::kExpanded) + L" Context: main.cpp:3, 1 problem\n<ide-context>\nline\n</ide-context>\n");
    cv.appendAssistant("Because.");
    EXPECT_NE(cv.text().find(L"\nClaude:\nBecause."), std::wstring::npos) << "the reply has its own header";
}
