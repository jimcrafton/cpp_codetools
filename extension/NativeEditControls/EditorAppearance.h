#pragma once

#include <cpptools/semantictokens.h>
#include <lex/highlight.h>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CodeToolsVsix
{
    class Settings;

    // What Options > Text Editor > Fonts and Colors sets: per language and theme the look of each kind of token and of
    // the editor's parts, and per language the font. What a language doesn't set it takes from All languages, which
    // takes it from the built-in scheme (lex::Theme, and the editor's own defaults for its parts). In the settings file:
    //   appearance: { cpp: { font: { family: "Consolas", size: 11 }, dark: { keyword: "#569CD6 bold" } } }
    // Plain data: the Options page edits a copy and writes changesFrom() the saved one.
    class EditorAppearance
    {
    public:
        static constexpr const char* kAll = "all";
        static constexpr const char* kKeyPrefix = "CodeTools.appearance.";
        static constexpr double kMinFontSize = 6.0;
        static constexpr double kMaxFontSize = 48.0;
        static constexpr double kBuiltInFontSize = 10.5;   // points: the editor's 14 px

        enum class Item
        {
            Keyword, Type, Function, Identifier, Constant, String, Number, Operator, Punctuation, Preprocessor, Comment,
            PropertyName, Error,
            Background, Text, LineNumbers, CurrentLine, Selection, Occurrence, ErrorSquiggle, WarningSquiggle, Inactive,
            // What a name stands for, in cpptools::SemanticKind's order, then its modifiers, in SemanticModifier's.
            SemanticNamespace, SemanticClass, SemanticEnum, SemanticEnumerator, SemanticAlias, SemanticTemplateParameter, SemanticConcept,
            SemanticFunction, SemanticMethod, SemanticField, SemanticLocal, SemanticParameter, SemanticGlobal, SemanticMacro, SemanticLabel,
            SemanticDeclaration, SemanticReadonly, SemanticDeprecated, SemanticStatic, SemanticVirtual,
            Count
        };
        enum class Group
        {
            Token,      // a kind of token
            Part,       // a part of the editor
            Semantic    // what a parse says of a name; drawn over its token's look, and not at all until it is set
        };
        struct ItemInfo
        {
            Item item;
            const char* key;      // in the settings file
            const char* title;    // in the Options page
            Group group;
            bool fontStyle;       // bold / italic / underline apply
            lex::StyleId style;   // a token's lex style (Default for the others)
        };
        static const std::vector<ItemInfo>& items();
        static const ItemInfo& info(Item item);

        struct Language
        {
            const char* id;      // in the settings file; kAll first
            const char* title;
        };
        static const std::vector<Language>& languages();

        struct Look
        {
            std::uint32_t color = 0;   // 0xAARRGGBB
            bool bold = false;
            bool italic = false;
            bool underline = false;
            bool operator==(const Look& other) const
            {
                return color == other.color && bold == other.bold && italic == other.italic && underline == other.underline;
            }
            bool operator!=(const Look& other) const { return !(*this == other); }
        };
        // "#RRGGBB" or "#RRGGBBAA", then any of bold, italic, underline; nullopt when it isn't that.
        static std::optional<Look> parseLook(const std::string& text);
        static std::string formatLook(const Look& look);

        struct Font
        {
            std::string family;   // empty: inherited
            double size = 0.0;    // points; 0: inherited
            bool operator==(const Font& other) const { return family == other.family && size == other.size; }
            bool operator!=(const Font& other) const { return !(*this == other); }
        };

        // Where a resolved value comes from: the language itself, All languages, or the built-in scheme. Lexer: a semantic
        // look nobody set, so the name keeps its token's (its value is the identifiers', the likeliest).
        enum class Source { Own, All, BuiltIn, Lexer };

        // What an editor of a language draws with, for one theme.
        struct Resolved
        {
            lex::Theme theme;   // the tokens' looks, with background and problem squiggle
            // The parts set by the user (by the language or All languages), and the names' built-in colors; a part not here
            // keeps the editor's default.
            std::map<Item, Look> parts;
            std::string family;   // empty: the editor's default monospace font
            double size = 0.0;    // points; 0: the editor's default
        };

        // The style names of the semantic looks set, by semanticIndex(): "semanticMethod.semanticVirtual"; "" where none applies.
        // A modifier's look goes over its kind's: its color in place of that one, its bold, italic and underline added.
        static constexpr std::size_t kSemanticIndexes = cpptools::kSemanticKindCount << cpptools::kSemanticModifierCount;
        static std::size_t semanticIndex(cpptools::SemanticKind kind, std::uint8_t modifiers)
        {
            return (static_cast<std::size_t>(kind) << cpptools::kSemanticModifierCount) | modifiers;
        }
        static std::vector<std::string> semanticStyles(const Resolved& look);
        static std::optional<Look> semanticLook(const Resolved& look, cpptools::SemanticKind kind, std::uint8_t modifiers);

        static EditorAppearance fromSettings(const Settings& settings);

        std::optional<Look> own(const std::string& language, bool dark, Item item) const;
        void set(const std::string& language, bool dark, Item item, std::optional<Look> look);
        // Drops what the language sets for one theme (its font stays).
        void clear(const std::string& language, bool dark);
        std::size_t ownCount(const std::string& language, bool dark) const;
        Look resolve(const std::string& language, bool dark, Item item, Source* from = nullptr) const;
        // The built-in look of an item: lex::Theme for a token, the editor's default (as near as one color can say) for a part.
        static Look builtIn(bool dark, Item item);
        // False for the kinds and modifiers of names that keep the lexer's color until one is set.
        static bool hasBuiltIn(Item item);

        Font ownFont(const std::string& language) const;
        void setFont(const std::string& language, const Font& font);
        // The family and size in use, with where each comes from.
        Font resolveFont(const std::string& language, Source* familyFrom = nullptr, Source* sizeFrom = nullptr) const;

        Resolved resolved(const std::string& language, bool dark) const;
        // Equal for two appearances exactly when resolved(language, dark) is (a cache key).
        std::string signature(const std::string& language, bool dark) const;

        // Settings keys (without kKeyPrefix's "CodeTools.") whose values differ from `saved`, each with its new JSON5
        // value (nullopt: remove the key).
        std::vector<std::pair<std::string, std::optional<std::wstring>>> changesFrom(const EditorAppearance& saved) const;

        bool operator==(const EditorAppearance& other) const;
        bool operator!=(const EditorAppearance& other) const { return !(*this == other); }

    private:
        struct LanguageData
        {
            Font font;
            std::map<Item, Look> dark;
            std::map<Item, Look> light;
            bool operator==(const LanguageData& other) const { return font == other.font && dark == other.dark && light == other.light; }
        };
        const LanguageData* find(const std::string& language) const;

        std::map<std::string, LanguageData> languages_;
    };
}
