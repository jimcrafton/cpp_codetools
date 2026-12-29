// The Options dialog's catalog: what it offers and how a change reaches the settings file.

#include "OptionsCatalog.h"

#include <gtest/gtest.h>

#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

using codetools::OptionChange;
using codetools::OptionDef;
using codetools::OptionsCatalog;
using S = CodeToolsVsix::Settings;

namespace
{
    const OptionDef& optionFor(const S::Def& setting)
    {
        for (const OptionDef& option : OptionsCatalog::options())
        {
            if (std::string(option.setting.key) == setting.key)
            {
                return option;
            }
        }
        throw std::runtime_error(std::string("no option for ") + setting.key);
    }

    std::vector<std::string> titles(const std::vector<const OptionDef*>& options)
    {
        std::vector<std::string> out;
        for (const OptionDef* option : options)
        {
            out.push_back(option->title);
        }
        return out;
    }
}

TEST(OptionsCatalog, EveryOptionIsInAKnownGroupWithAParentBeforeIt)
{
    std::set<std::string> seen;
    for (const codetools::OptionGroup& group : OptionsCatalog::groups())
    {
        const std::size_t slash = group.path.rfind('/');
        if (slash != std::string::npos)
        {
            EXPECT_EQ(seen.count(group.path.substr(0, slash)), 1u) << group.path;
        }
        seen.insert(group.path);
    }
    for (const OptionDef& option : OptionsCatalog::options())
    {
        EXPECT_EQ(seen.count(option.group), 1u) << option.title;
        if (option.kind != OptionDef::Kind::Note)
        {
            EXPECT_EQ(OptionsCatalog::check(option, std::wstring(option.setting.defaultValue, option.setting.defaultValue +
                                                                                                std::strlen(option.setting.defaultValue))),
                      "")
                << option.title << ": the default must be a value the dialog accepts";
        }
    }
}

TEST(OptionsCatalog, AGroupHoldsItsSubgroupsOptions)
{
    EXPECT_EQ(OptionsCatalog::inGroup("Text Editor").size(), OptionsCatalog::inGroup("Text Editor/C++").size() + OptionsCatalog::inGroup("Text Editor/bob").size() +
              OptionsCatalog::inGroup("Text Editor/Large Files").size() + OptionsCatalog::inGroup("Text Editor/Formatting").size() + OptionsCatalog::inGroup("Text Editor/Git").size());
    EXPECT_EQ(titles(OptionsCatalog::inGroup("Claude/MCP Server")), std::vector<std::string>{"Policy"});
    EXPECT_EQ(OptionsCatalog::inGroup("Claude").size(), 5u);
}

TEST(OptionsCatalog, SearchNeedsEveryWordAndIgnoresCase)
{
    EXPECT_EQ(titles(OptionsCatalog::search("WRAP")), std::vector<std::string>{"Word wrap"});
    EXPECT_EQ(titles(OptionsCatalog::search("mcp policy")), std::vector<std::string>{"Policy"}) << "the group's name counts";
    EXPECT_TRUE(OptionsCatalog::search("wrap zebra").empty());
    EXPECT_TRUE(OptionsCatalog::search("  ").empty());
}

TEST(OptionsCatalog, ValuesAreCheckedBeforeTheyAreWritten)
{
    const OptionDef& fade = optionFor(S::kFadeStrength);
    EXPECT_EQ(OptionsCatalog::check(fade, L"100"), "");
    EXPECT_EQ(OptionsCatalog::check(fade, L"101"), "must be from 0 to 100");
    EXPECT_EQ(OptionsCatalog::check(fade, L"-1"), "must be a whole number from 0 to 100");
    EXPECT_EQ(OptionsCatalog::check(fade, L""), "must be a whole number from 0 to 100");
    EXPECT_EQ(OptionsCatalog::check(fade, L"99999999999"), "must be a whole number from 0 to 100");
    EXPECT_EQ(OptionsCatalog::check(optionFor(S::kMcpPolicy), L"everything"), "is not one of the choices");
    EXPECT_EQ(OptionsCatalog::check(optionFor(S::kClaudeModels), L"opus, claude-sonnet-5-5"), "");
    EXPECT_EQ(OptionsCatalog::check(optionFor(S::kClaudeModels), L"opus\nhaiku"), "must be one line");
}

TEST(OptionsCatalog, AChangeIsSetInPlaceAndADefaultRemovesItsKey)
{
    const std::wstring source = L"// mine\n{\n  editor: {\n    wordWrap: true, // I like it\n  },\n  mcp: { policy: \"read-only\" },\n}\n";
    const std::vector<OptionChange> changes = {
        {&optionFor(S::kWordWrap), L"false"},           // the default: removed, with its empty object
        {&optionFor(S::kMcpPolicy), L"full"},           // set where it is
        {&optionFor(S::kClaudeMaxTurns), L"80"},        // added
    };
    const std::optional<std::wstring> out = OptionsCatalog::applyChanges(source, changes);
    ASSERT_TRUE(out);
    EXPECT_EQ(*out, L"// mine\n{\n  editor: {\n    // I like it\n  },\n  mcp: { policy: \"full\" },\n  claude: { maxTurns: 80 },\n}\n");
}

TEST(OptionsCatalog, AKeyChangeSetsOrRemovesItsNestedKey)
{
    const std::wstring source = L"{\n  appearance: { cpp: { dark: { keyword: \"#112233\" } } },\n}\n";
    const std::vector<codetools::KeyChange> changes = {
        {"CodeTools.appearance.cpp.dark.keyword", std::nullopt},
        {"CodeTools.appearance.all.light.selection", std::wstring(L"\"#FF000040\"")},
    };
    const std::optional<std::wstring> out = OptionsCatalog::applyKeyChanges(source, changes);
    ASSERT_TRUE(out);
    EXPECT_EQ(out->find(L"cpp"), std::wstring::npos) << "the emptied objects go too";
    EXPECT_NE(out->find(L"selection: \"#FF000040\""), std::wstring::npos);
    EXPECT_EQ(out->find(L"appearance"), out->rfind(L"appearance")) << "added to the object that is there";
}

TEST(OptionsCatalog, ABrokenFileIsNotWritten)
{
    EXPECT_FALSE(OptionsCatalog::applyChanges(L"{ editor: ", {{&optionFor(S::kWordWrap), L"true"}}));

    const std::filesystem::path path = std::filesystem::temp_directory_path() / "codetools_options_test.json5";
    {
        std::ofstream out(path, std::ios::binary);
        out << "{ editor: ";
    }
    EXPECT_EQ(OptionsCatalog::writeChanges(path, {{&optionFor(S::kWordWrap), L"true"}}),
              "codetools_options_test.json5 has errors; open it and fix them first");
    EXPECT_EQ(OptionsCatalog::writeChanges(path, {{&optionFor(S::kFadeStrength), L"500"}}), "Inactive code fade must be from 0 to 100");

    std::filesystem::remove(path);
    EXPECT_EQ(OptionsCatalog::writeChanges(path, {{&optionFor(S::kWordWrap), L"true"}}), "") << "a missing file is made";
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    EXPECT_EQ(text.str(), "{\n  editor: { wordWrap: true }\n}\n");
    in.close();
    std::filesystem::remove(path);
}

TEST(OptionsCatalog, ToolsAndDirectoriesHasTheFolderListsAndBobsPathsUnderTheirOldNames)
{
    std::vector<std::string> keys;
    for (const OptionDef* option : OptionsCatalog::inGroup("Build/Tools and Directories"))
    {
        if (option->kind != OptionDef::Kind::Note)
        {
            keys.push_back(option->setting.key);
        }
    }
    EXPECT_EQ(keys, (std::vector<std::string>{"CodeTools.build.toolFolders", "CodeTools.build.includeFolders", "CodeTools.build.libraryFolders",
                                              "CodeTools.build.namedFolders", "CodeTools.build.winstaller", "CodeTools.bob.root", "CodeTools.bob.qemu", "CodeTools.bob.ovmf"}));
    std::wstring list;
    for (int i = 0; i < 40; ++i)
    {
        list += L"D:\\code\\library\\include;";
    }
    EXPECT_EQ(OptionsCatalog::check(optionFor(S::kIncludeFolders), list), "") << "a long list fits";
}
