// GUI test of Tools > Options (docs/ide-plan.md I-1): real clicks and keys, a settings file of its own (--settings).
#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>

namespace {

namespace fs = std::filesystem;

class OptionsFolder {
public:
    explicit OptionsFolder(const std::string& settingsText = "// mine\n{\n  mcp: { policy: \"read-only\" }, // keep\n}\n") {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_options_" + std::to_string(::GetTickCount64()));
        fs::create_directories(root_ / "project");
        std::ofstream(settings(), std::ios::binary) << settingsText;
    }
    ~OptionsFolder() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path settings() const { return root_ / "settings.json5"; }
    fs::path project() const { return root_ / "project"; }
    std::vector<std::string> arguments() const {
        return { (root_ / "project").string(), "--session", (root_ / "session.json5").string(), "--settings", settings().string(), "--no-mcp" };
    }
    std::string text() const {
        std::ifstream in(settings(), std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

private:
    fs::path root_;
};

bool waitFor(std::chrono::milliseconds timeout, const std::function<bool()>& done) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        try {
            if (done()) {
                return true;
            }
        } catch (const std::exception&) {
        }
        ::Sleep(100);
    }
    return false;
}

// A view's text property, without the JSON quotes the driver gives it in.
std::string textProperty(guitest::App& app, const std::string& name) {
    std::string text = app.property(name, "text");
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
        text = text.substr(1, text.size() - 2);
    }
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            ++i;   // \" and \\: the only escapes these labels need
        }
        out += text[i];
    }
    return out;
}

void openOptions(guitest::App& app) {
    app.chooseMenuItem("menuBar", "Tools", "Options...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("optionToggle.editor.wordWrap").visible; }));
}

bool gone(guitest::App& app, const std::string& name) {
    return waitFor(std::chrono::seconds(10), [&]() {
        try {
            app.find(name);
            return false;
        } catch (const std::exception&) {
            return true;
        }
    });
}

} // namespace

TEST(CodetoolsOptionsGui, ChangesAreWrittenIntoTheSettingsFileKeepingWhatTheUserWrote) {
    OptionsFolder folder;
    guitest::App app(CODETOOLS_EXE, folder.arguments());

    app.chooseMenuItem("menuBar", "Tools", "Options...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("optionToggle.editor.wordWrap").visible; }));
    EXPECT_EQ(textProperty(app, "optionsTitle"), "Text Editor");
    EXPECT_FALSE(app.find("optionsApply").enabled) << "nothing to apply yet";

    // A checkbox, then Apply: written beside the user's own text.
    app.click("optionToggle.editor.wordWrap");
    EXPECT_EQ(textProperty(app, "optionsStatus"), "1 change not applied");
    EXPECT_EQ(textProperty(app, "optionReset.editor.wordWrap"), "Reset");
    app.click("optionsApply");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return folder.text().find("wordWrap: true") != std::string::npos; })) << folder.text();
    EXPECT_NE(folder.text().find("// mine"), std::string::npos) << folder.text();
    EXPECT_NE(folder.text().find("// keep"), std::string::npos) << folder.text();
    EXPECT_FALSE(app.find("optionsApply").enabled);

    // Search finds a setting in another group; its Reset puts the default back, which takes the key out of the file.
    app.click("optionsSearch");
    app.type(L"policy");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("optionChoice.mcp.policy").visible; }));
    EXPECT_EQ(textProperty(app, "optionsTitle"), "Search results");
    app.click("optionReset.mcp.policy");
    EXPECT_EQ(textProperty(app, "optionReset.mcp.policy"), "");

    // A number out of range cannot be applied.
    app.clickRow("optionsTree", "Panel");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("optionNumber.claude.maxTurns").visible; }));
    EXPECT_EQ(textProperty(app, "optionsSearch"), "") << "picking a group ends the search";
    app.click("optionNumber.claude.maxTurns");
    app.key('A', true);
    app.type(L"999");
    EXPECT_EQ(textProperty(app, "optionsStatus"), "Steps per prompt must be from 1 to 500");
    EXPECT_FALSE(app.find("optionsApply").enabled);
    app.key('A', true);
    app.type(L"80");
    EXPECT_EQ(textProperty(app, "optionsStatus"), "2 changes not applied");

    app.click("optionsOk");
    ASSERT_TRUE(gone(app, "optionsOk"));
    const std::string text = folder.text();
    EXPECT_NE(text.find("claude: { maxTurns: 80 }"), std::string::npos) << text;
    EXPECT_EQ(text.find("policy"), std::string::npos) << "the default is not written:\n" << text;
    EXPECT_NE(text.find("// keep"), std::string::npos) << text;

    // Opened again: the dialog shows what the file now holds.
    app.chooseMenuItem("menuBar", "Tools", "Options...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("optionToggle.editor.wordWrap").visible; }));
    EXPECT_EQ(textProperty(app, "optionReset.editor.wordWrap"), "Reset") << "word wrap is on, not the default";
    app.click("optionsCancel");
    ASSERT_TRUE(gone(app, "optionsCancel"));
    EXPECT_TRUE(app.closeWindow());
}

// Fonts and Colors: a C++ color set in the page reaches the file and an open C++ editor; Reset takes it out again.
TEST(CodetoolsOptionsGui, FontsAndColorsSetsACppColorThatTheEditorDraws) {
    OptionsFolder folder;
    std::ofstream(folder.project() / "main.cpp", std::ios::binary) << "int main()\n{\n    return 0;\n}\n";
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "main.cpp"); return true; }));
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("return 0") != std::string::npos; }));
    const auto reddish = [](unsigned rgb) { return ((rgb >> 16) & 0xFF) > 0xA0 && ((rgb >> 8) & 0xFF) < 0x40; };
    EXPECT_FALSE(reddish(app.colorOf("cppEditorText")));

    openOptions(app);
    ASSERT_FALSE(HasFatalFailure());
    app.clickRow("optionsTree", "Fonts and Colors");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("fcLanguages").visible; }));
    EXPECT_FALSE(app.find("optionsScroll").visible) << "the page stands in for the option rows";
    const std::string theme = app.segment("fcTheme", 0).number("selected", -1.0) == 0.0 ? "dark" : "light";

    app.clickSegment("fcLanguages", 1);   // C++
    app.clickRow("fcItems", "Background");
    EXPECT_EQ(textProperty(app, "fcItemSource"), "Built in");
    app.click("fcHex");
    app.key('A', true);
    app.type(L"#C81E1E");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return textProperty(app, "fcItemSource") == "Set for C++"; }));
    EXPECT_EQ(textProperty(app, "optionsStatus"), "1 change not applied");
    EXPECT_TRUE(reddish(app.colorOf("fcPreview"))) << "the preview shows it before it is applied";

    app.clickRow("fcItems", "Keyword");
    app.click("fcBold");
    EXPECT_EQ(textProperty(app, "optionsStatus"), "2 changes not applied");

    app.click("optionsOk");
    ASSERT_TRUE(gone(app, "optionsOk"));
    const std::string text = folder.text();
    EXPECT_NE(text.find("background: \"#C81E1E\""), std::string::npos) << text;
    EXPECT_NE(text.find(" bold\""), std::string::npos) << text;
    EXPECT_NE(text.find(theme + ": {"), std::string::npos) << text;
    EXPECT_NE(text.find("// keep"), std::string::npos) << text;
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return reddish(app.colorOf("cppEditorText")); })) << "the open editor follows";

    // Reset C++ to All languages: the keys go, and the editor goes back.
    openOptions(app);
    ASSERT_FALSE(HasFatalFailure());
    app.clickRow("optionsTree", "Fonts and Colors");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("fcLanguages").visible; }));
    app.clickSegment("fcLanguages", 1);
    EXPECT_EQ(textProperty(app, "fcResetLanguage"), "Reset C++ to All languages");
    app.click("fcResetLanguage");
    app.click("optionsOk");
    ASSERT_TRUE(gone(app, "optionsOk"));
    EXPECT_EQ(folder.text().find("appearance"), std::string::npos) << folder.text();
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !reddish(app.colorOf("cppEditorText")); }));
    EXPECT_TRUE(app.closeWindow());
}

TEST(CodetoolsOptionsGui, CancelLeavesTheFileAsItWas) {
    OptionsFolder folder;
    const std::string before = folder.text();
    guitest::App app(CODETOOLS_EXE, folder.arguments());

    openOptions(app);
    ASSERT_FALSE(HasFatalFailure());
    app.click("optionToggle.editor.wordWrap");
    app.clickRow("optionsTree", "Designer");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("optionNumber.designer.handleSize").visible; }));
    app.click("optionNumber.designer.handleSize");
    app.key('A', true);
    app.type(L"9");
    EXPECT_EQ(textProperty(app, "optionsStatus"), "2 changes not applied") << "an edit in another group is kept";
    app.click("optionsCancel");
    ASSERT_TRUE(gone(app, "optionsCancel"));
    EXPECT_EQ(folder.text(), before);

    openOptions(app);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(textProperty(app, "optionReset.editor.wordWrap"), "") << "nothing kept from the cancelled edit";
    EXPECT_EQ(textProperty(app, "optionValueText.editor.wordWrap"), "Off");
    app.click("optionsCancel");
    ASSERT_TRUE(gone(app, "optionsCancel"));
    EXPECT_TRUE(app.closeWindow());
}

TEST(CodetoolsOptionsGui, AFileWithErrorsIsNotTouched) {
    const std::string broken = "{ editor: { wordWrap: true, }\n";   // the closing brace is missing
    OptionsFolder folder(broken);
    guitest::App app(CODETOOLS_EXE, folder.arguments());

    openOptions(app);
    ASSERT_FALSE(HasFatalFailure());
    app.click("optionToggle.editor.inactiveNotes");
    app.click("optionsOk");
    EXPECT_EQ(textProperty(app, "optionsStatus"), "settings.json5 has errors; open it and fix them first");
    EXPECT_TRUE(app.find("optionsOk").visible) << "the dialog stays open";
    EXPECT_EQ(folder.text(), broken);
    app.click("optionsCancel");
    ASSERT_TRUE(gone(app, "optionsCancel"));
    EXPECT_TRUE(app.closeWindow());
}

TEST(CodetoolsOptionsGui, OpenSettingsFileSavesTheChangesAndOpensItInAnEditor) {
    OptionsFolder folder;
    guitest::App app(CODETOOLS_EXE, folder.arguments());

    openOptions(app);
    ASSERT_FALSE(HasFatalFailure());
    app.click("optionToggle.editor.wordWrap");
    app.click("optionsOpenFile");
    ASSERT_TRUE(gone(app, "optionsOk"));
    EXPECT_NE(folder.text().find("wordWrap: true"), std::string::npos) << folder.text();
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("cppEditorText").find("wordWrap: true") != std::string::npos; }))
        << app.textOf("cppEditorText");
    EXPECT_NE(app.textOf("cppEditorText").find("// keep"), std::string::npos);
    EXPECT_TRUE(app.closeWindow());
}

TEST(CodetoolsOptionsGui, AChoiceIsPickedWithTheKeyboardAndSearchSaysWhenNothingMatches) {
    OptionsFolder folder;
    guitest::App app(CODETOOLS_EXE, folder.arguments());

    openOptions(app);
    ASSERT_FALSE(HasFatalFailure());
    app.click("optionsSearch");
    app.type(L"zebra");
    EXPECT_EQ(textProperty(app, "optionsSubtitle"), "No option matches \"zebra\".");
    EXPECT_TRUE(gone(app, "optionToggle.editor.wordWrap")) << "no rows";

    app.clickRow("optionsTree", "MCP Server");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("optionChoice.mcp.policy").visible; }));
    EXPECT_EQ(textProperty(app, "optionsTitle"), "MCP Server");
    app.click("optionChoice.mcp.policy");   // focus; only its arrow button opens the list
    app.key(VK_DOWN);                       // read-only -> standard, the default
    EXPECT_EQ(textProperty(app, "optionReset.mcp.policy"), "");
    app.key(VK_DOWN);                       // -> full
    EXPECT_EQ(textProperty(app, "optionReset.mcp.policy"), "Reset");
    app.click("optionsApply");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return folder.text().find("policy: \"full\"") != std::string::npos; })) << folder.text();
    app.click("optionsCancel");   // nothing left to apply
    ASSERT_TRUE(gone(app, "optionsCancel"));
    EXPECT_NE(folder.text().find("policy: \"full\""), std::string::npos) << folder.text();
    EXPECT_TRUE(app.closeWindow());
}

TEST(CodetoolsOptionsGui, EscapeCancelsTheDialog) {
    OptionsFolder folder;
    const std::string before = folder.text();
    guitest::App app(CODETOOLS_EXE, folder.arguments());

    openOptions(app);
    ASSERT_FALSE(HasFatalFailure());
    app.click("optionToggle.editor.wordWrap");
    EXPECT_EQ(textProperty(app, "optionsStatus"), "1 change not applied");
    app.key(VK_ESCAPE);
    ASSERT_TRUE(gone(app, "optionsOk"));
    EXPECT_EQ(folder.text(), before);
    EXPECT_TRUE(app.closeWindow());
}

TEST(CodetoolsOptionsGui, AnIncludeFolderIsUsedByTheNextBuild) {
    OptionsFolder folder;
    const auto write = [](const fs::path& file, const std::string& text) {
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    };
    const fs::path includes = folder.settings().parent_path() / "shared";
    write(includes / "shared.h", "#pragma once\n");
    write(folder.project() / "CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}", "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
    write(folder.project() / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n");
    write(folder.project() / "main.cpp", "#include <shared.h>\nint main() { return 0; }\n");
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    const auto builds = [&](const std::string& result) {
        app.chooseMenuItem("menuBar", "Build", "Build");
        return waitFor(std::chrono::minutes(3), [&]() { return textProperty(app, "buildStatus").find(result) != std::string::npos; });
    };
    ASSERT_TRUE(builds("failed")) << textProperty(app, "buildStatus");

    openOptions(app);
    ASSERT_FALSE(HasFatalFailure());
    app.clickRow("optionsTree", "Tools and Directories");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("optionNumber.build.includeFolders").visible; }));
    app.click("optionNumber.build.includeFolders");
    app.type(includes.wstring());
    app.click("optionsOk");
    ASSERT_TRUE(gone(app, "optionsOk"));
    EXPECT_NE(folder.text().find("includeFolders:"), std::string::npos) << folder.text();
    ASSERT_TRUE(builds("succeeded")) << textProperty(app, "buildStatus") << "\n" << app.textOf("buildOutput");
    EXPECT_TRUE(app.closeWindow());
}
