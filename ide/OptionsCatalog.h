#pragma once

#include <Settings.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace codetools
{
    // One setting as the Options dialog shows it. A Note has no key: text only (a value kept elsewhere).
    struct OptionDef
    {
        enum class Kind
        {
            Bool,
            Int,
            Choice,
            Text,
            Note
        };

        CodeToolsVsix::Settings::Def setting;
        std::string group;   // an OptionGroup path
        std::string title;
        std::string description;
        Kind kind = Kind::Bool;
        int minValue = 0;
        int maxValue = 0;
        std::string unit;
        std::vector<std::string> choices;
        std::string note;   // Note: shown where the control would be
    };

    // A node of the dialog's tree. path: "Claude/MCP Server"; a parent's path is the prefix before the last '/'.
    struct OptionGroup
    {
        std::string path;
        std::string title;
        std::string description;

        std::size_t depth() const;
    };

    // A change the dialog makes: the option and its new value, as Settings stores it ("true", "40", "full").
    using OptionChange = std::pair<const OptionDef*, std::wstring>;
    // A change by settings key ("CodeTools.appearance.cpp.dark.keyword") with its JSON5 value; nullopt removes the key.
    using KeyChange = std::pair<std::string, std::optional<std::wstring>>;

    // What the Options dialog offers and how a change reaches the settings file (docs/ide-plan.md I-1).
    class OptionsCatalog
    {
    public:
        static constexpr std::size_t kMaxTextChars = 4000;   // a list of folders
        // A group with a page of its own (FontsColorsPage) in place of option rows.
        static constexpr const char* kFontsAndColors = "Text Editor/Fonts and Colors";
        // The group the dialog adds the open folder's always allowed commands to.
        static constexpr const char* kCommands = "Claude/Commands";

        // Tree order: each group after its parent.
        static const std::vector<OptionGroup>& groups();
        static const std::vector<OptionDef>& options();
        static const OptionGroup* group(const std::string& path);

        // The group's options and its subgroups', in catalog order.
        static std::vector<const OptionDef*> inGroup(const std::string& path);
        // Options whose title, description or group title holds every word of query (case ignored). Empty query: none.
        static std::vector<const OptionDef*> search(const std::string& query);

        // "CodeTools.editor.wordWrap" -> {editor, wordWrap}: the file's nesting.
        static std::vector<std::wstring> keyPath(const std::string& key);
        // The value as JSON5 text: true, 40, "full".
        static std::wstring rawValue(const OptionDef& option, const std::wstring& value);
        // Why value cannot be stored for option; empty when it can.
        static std::string check(const OptionDef& option, const std::wstring& value);

        // source with the changes made: a default value removes its key, anything else is set. Comments, layout and other keys
        // stay. nullopt: source has errors (or a key's parent is not an object).
        static std::optional<std::wstring> applyChanges(std::wstring_view source, const std::vector<OptionChange>& changes);
        static std::optional<std::wstring> applyKeyChanges(std::wstring_view source, const std::vector<KeyChange>& changes);
        // applyChanges and applyKeyChanges on the file at path (missing = empty). Returns the problem, empty on success.
        static std::string writeChanges(const std::filesystem::path& path, const std::vector<OptionChange>& changes,
                                        const std::vector<KeyChange>& keyChanges);
        static std::string writeChanges(const std::filesystem::path& path, const std::vector<OptionChange>& changes);
    };
}
