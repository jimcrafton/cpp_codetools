#include "EditorAppearance.h"

#include "Settings.h"

#include <newui/utils.h>

#include <cstdio>
#include <sstream>
#include <stdexcept>

namespace CodeToolsVsix
{
    namespace
    {
        using Item = EditorAppearance::Item;
        using lex::StyleId;

        const char* themeKey(bool dark)
        {
            return dark ? "dark" : "light";
        }

        std::string lower(std::string text)
        {
            for (char& c : text)
            {
                if (c >= 'A' && c <= 'Z')
                {
                    c = static_cast<char>(c - 'A' + 'a');
                }
            }
            return text;
        }

        bool parseHex(const std::string& digits, std::uint32_t& out)
        {
            out = 0;
            for (const char c : digits)
            {
                out <<= 4;
                if (c >= '0' && c <= '9')
                {
                    out |= static_cast<std::uint32_t>(c - '0');
                }
                else if (c >= 'a' && c <= 'f')
                {
                    out |= static_cast<std::uint32_t>(c - 'a' + 10);
                }
                else if (c >= 'A' && c <= 'F')
                {
                    out |= static_cast<std::uint32_t>(c - 'A' + 10);
                }
                else
                {
                    return false;
                }
            }
            return true;
        }

        std::wstring quoted(const std::string& text)
        {
            std::wstring out = L"\"";
            for (const wchar_t c : newui::utf8ToWide(text))
            {
                if (c == L'"' || c == L'\\')
                {
                    out += L'\\';
                }
                out += c;
            }
            return out + L"\"";
        }

        std::string formatSize(double size)
        {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%g", size);
            return buffer;
        }
    }

    const std::vector<EditorAppearance::ItemInfo>& EditorAppearance::items()
    {
        static const std::vector<ItemInfo> all = {
            { Item::Keyword, "keyword", "Keyword", Group::Token, true, StyleId::Keyword },
            { Item::Type, "type", "Type", Group::Token, true, StyleId::Type },
            { Item::Function, "function", "Function", Group::Token, true, StyleId::Function },
            { Item::Identifier, "identifier", "Identifier", Group::Token, true, StyleId::Identifier },
            { Item::Constant, "constant", "Constant", Group::Token, true, StyleId::Constant },
            { Item::String, "string", "String", Group::Token, true, StyleId::String },
            { Item::Number, "number", "Number", Group::Token, true, StyleId::Number },
            { Item::Operator, "operator", "Operator", Group::Token, true, StyleId::Operator },
            { Item::Punctuation, "punctuation", "Punctuation", Group::Token, true, StyleId::Punctuation },
            { Item::Preprocessor, "preprocessor", "Preprocessor", Group::Token, true, StyleId::Preprocessor },
            { Item::Comment, "comment", "Comment", Group::Token, true, StyleId::Comment },
            { Item::PropertyName, "propertyName", "Property name", Group::Token, true, StyleId::PropertyName },
            { Item::Error, "error", "Error token", Group::Token, true, StyleId::Error },
            { Item::Background, "background", "Background", Group::Part, false, StyleId::Default },
            { Item::Text, "text", "Plain text", Group::Part, false, StyleId::Default },
            { Item::LineNumbers, "lineNumbers", "Line numbers", Group::Part, false, StyleId::Default },
            { Item::CurrentLine, "currentLine", "Current line", Group::Part, false, StyleId::Default },
            { Item::Selection, "selection", "Selection", Group::Part, false, StyleId::Default },
            { Item::Occurrence, "occurrence", "Other uses of a name", Group::Part, false, StyleId::Default },
            { Item::ErrorSquiggle, "errorSquiggle", "Error squiggle", Group::Part, false, StyleId::Default },
            { Item::WarningSquiggle, "warningSquiggle", "Warning squiggle", Group::Part, false, StyleId::Default },
            { Item::Inactive, "inactive", "Inactive code", Group::Part, false, StyleId::Default },
            { Item::SemanticNamespace, "semanticNamespace", "Namespace, module", Group::Semantic, true, StyleId::Default },
            { Item::SemanticClass, "semanticClass", "Class, struct, union, record", Group::Semantic, true, StyleId::Default },
            { Item::SemanticEnum, "semanticEnum", "Enum", Group::Semantic, true, StyleId::Default },
            { Item::SemanticEnumerator, "semanticEnumerator", "Enumerator", Group::Semantic, true, StyleId::Default },
            { Item::SemanticAlias, "semanticAlias", "Typedef or alias", Group::Semantic, true, StyleId::Default },
            { Item::SemanticTemplateParameter, "semanticTemplateParameter", "Template parameter", Group::Semantic, true, StyleId::Default },
            { Item::SemanticConcept, "semanticConcept", "Concept, protocol", Group::Semantic, true, StyleId::Default },
            { Item::SemanticFunction, "semanticFunction", "Function", Group::Semantic, true, StyleId::Default },
            { Item::SemanticMethod, "semanticMethod", "Member function, message", Group::Semantic, true, StyleId::Default },
            { Item::SemanticField, "semanticField", "Field", Group::Semantic, true, StyleId::Default },
            { Item::SemanticLocal, "semanticLocal", "Local variable", Group::Semantic, true, StyleId::Default },
            { Item::SemanticParameter, "semanticParameter", "Parameter", Group::Semantic, true, StyleId::Default },
            { Item::SemanticGlobal, "semanticGlobal", "Global variable, constant", Group::Semantic, true, StyleId::Default },
            { Item::SemanticMacro, "semanticMacro", "Macro", Group::Semantic, true, StyleId::Default },
            { Item::SemanticLabel, "semanticLabel", "Label", Group::Semantic, true, StyleId::Default },
            { Item::SemanticDeclaration, "semanticDeclaration", "Where it is declared", Group::Semantic, true, StyleId::Default },
            { Item::SemanticReadonly, "semanticReadonly", "Read-only (const)", Group::Semantic, true, StyleId::Default },
            { Item::SemanticDeprecated, "semanticDeprecated", "Deprecated", Group::Semantic, true, StyleId::Default },
            { Item::SemanticStatic, "semanticStatic", "Static member", Group::Semantic, true, StyleId::Default },
            { Item::SemanticVirtual, "semanticVirtual", "Virtual or abstract", Group::Semantic, true, StyleId::Default },
        };
        return all;
    }

    const EditorAppearance::ItemInfo& EditorAppearance::info(Item item)
    {
        const std::vector<ItemInfo>& all = items();
        const std::size_t index = static_cast<std::size_t>(item);
        if (index >= all.size() || all[index].item != item)
        {
            throw std::runtime_error("EditorAppearance::info: items() is out of order");
        }
        return all[index];
    }

    const std::vector<EditorAppearance::Language>& EditorAppearance::languages()
    {
        static const std::vector<Language> all = {
            { kAll, "All languages" },
            { "cpp", "C++" },
            { "bob", "bob" },
            { "cmake", "CMake" },
            { "text", "Plain text" },
        };
        return all;
    }

    std::optional<EditorAppearance::Look> EditorAppearance::parseLook(const std::string& text)
    {
        std::istringstream words(text);
        std::string color;
        if (!(words >> color) || color.size() < 2 || color[0] != '#')
        {
            return std::nullopt;
        }
        const std::string digits = color.substr(1);
        std::uint32_t value = 0;
        if ((digits.size() != 6 && digits.size() != 8) || !parseHex(digits, value))
        {
            return std::nullopt;
        }
        Look look;
        look.color = digits.size() == 6 ? (0xFF000000u | value) : ((value >> 8) | ((value & 0xFFu) << 24));
        std::string word;
        while (words >> word)
        {
            word = lower(word);
            if (word == "bold")
            {
                look.bold = true;
            }
            else if (word == "italic")
            {
                look.italic = true;
            }
            else if (word == "underline")
            {
                look.underline = true;
            }
            else
            {
                return std::nullopt;
            }
        }
        return look;
    }

    std::string EditorAppearance::formatLook(const Look& look)
    {
        char buffer[16];
        const std::uint32_t alpha = look.color >> 24;
        if (alpha == 0xFF)
        {
            std::snprintf(buffer, sizeof(buffer), "#%06X", look.color & 0xFFFFFFu);
        }
        else
        {
            std::snprintf(buffer, sizeof(buffer), "#%06X%02X", look.color & 0xFFFFFFu, alpha);
        }
        std::string out = buffer;
        if (look.bold)
        {
            out += " bold";
        }
        if (look.italic)
        {
            out += " italic";
        }
        if (look.underline)
        {
            out += " underline";
        }
        return out;
    }

    EditorAppearance EditorAppearance::fromSettings(const Settings& settings)
    {
        EditorAppearance out;
        const std::string prefix = kKeyPrefix;
        for (const auto& [key, value] : settings.valuesWithPrefix(prefix))
        {
            // <language>.<dark|light>.<item> or <language>.font.<family|size>
            const std::string rest = key.substr(prefix.size());
            const std::size_t first = rest.find('.');
            const std::size_t second = first == std::string::npos ? std::string::npos : rest.find('.', first + 1);
            if (second == std::string::npos || rest.find('.', second + 1) != std::string::npos)
            {
                continue;
            }
            const std::string language = rest.substr(0, first);
            const std::string group = rest.substr(first + 1, second - first - 1);
            const std::string name = rest.substr(second + 1);
            const std::string text = newui::wideToUtf8(value);
            if (group == "font")
            {
                Font font = out.ownFont(language);
                if (name == "family")
                {
                    font.family = text;
                }
                else if (name == "size")
                {
                    try
                    {
                        const double size = std::stod(text);
                        if (size >= kMinFontSize && size <= kMaxFontSize)
                        {
                            font.size = size;
                        }
                    }
                    catch (const std::exception&)
                    {
                    }
                }
                out.setFont(language, font);
                continue;
            }
            if (group != "dark" && group != "light")
            {
                continue;
            }
            for (const ItemInfo& item : items())
            {
                if (name == item.key)
                {
                    std::optional<Look> look = parseLook(text);
                    if (look && !item.fontStyle)
                    {
                        look->bold = look->italic = look->underline = false;
                    }
                    if (look)
                    {
                        out.set(language, group == "dark", item.item, look);
                    }
                    break;
                }
            }
        }
        return out;
    }

    const EditorAppearance::LanguageData* EditorAppearance::find(const std::string& language) const
    {
        const auto it = languages_.find(language);
        return it == languages_.end() ? nullptr : &it->second;
    }

    std::optional<EditorAppearance::Look> EditorAppearance::own(const std::string& language, bool dark, Item item) const
    {
        const LanguageData* data = find(language);
        if (data == nullptr)
        {
            return std::nullopt;
        }
        const std::map<Item, Look>& looks = dark ? data->dark : data->light;
        const auto it = looks.find(item);
        if (it == looks.end())
        {
            return std::nullopt;
        }
        return it->second;
    }

    void EditorAppearance::set(const std::string& language, bool dark, Item item, std::optional<Look> look)
    {
        LanguageData& data = languages_[language];
        std::map<Item, Look>& looks = dark ? data.dark : data.light;
        if (look)
        {
            looks[item] = *look;
        }
        else
        {
            looks.erase(item);
        }
    }

    void EditorAppearance::clear(const std::string& language, bool dark)
    {
        const auto it = languages_.find(language);
        if (it != languages_.end())
        {
            (dark ? it->second.dark : it->second.light).clear();
        }
    }

    std::size_t EditorAppearance::ownCount(const std::string& language, bool dark) const
    {
        const LanguageData* data = find(language);
        return data == nullptr ? 0 : (dark ? data->dark : data->light).size();
    }

    bool EditorAppearance::hasBuiltIn(Item item)
    {
        return info(item).group != Group::Semantic || item == Item::SemanticNamespace || item == Item::SemanticField ||
               item == Item::SemanticParameter || item == Item::SemanticMacro;
    }

    EditorAppearance::Look EditorAppearance::builtIn(bool dark, Item item)
    {
        const ItemInfo& about = info(item);
        const lex::Theme theme = dark ? lex::Theme::dark() : lex::Theme::light();
        if (about.group == Group::Semantic)
        {
            // A few, apart from the tokens' own colors; the other names stay as the lexer colors them.
            Look look = builtIn(dark, Item::Identifier);
            switch (item)
            {
            case Item::SemanticNamespace:
                look.color = dark ? 0xFF8DB3A8u : 0xFF4F6F68u;
                break;
            case Item::SemanticField:
                look.color = dark ? 0xFFF0A6CAu : 0xFFA0306Bu;
                break;
            case Item::SemanticParameter:
                look.color = dark ? 0xFFF5C26Bu : 0xFF9C5700u;
                break;
            case Item::SemanticMacro:
                look.color = dark ? 0xFFBD93F9u : 0xFF7B2FBEu;
                break;
            default:
                break;
            }
            return look;
        }
        if (about.group == Group::Token)
        {
            const lex::TextStyle& style = theme.style(about.style);
            Look look;
            look.color = style.foreground;
            look.bold = (style.font & lex::FontFlag_Bold) != 0;
            look.italic = (style.font & lex::FontFlag_Italic) != 0;
            look.underline = (style.font & lex::FontFlag_Underline) != 0;
            return look;
        }
        // The editor's own defaults, as near as one color can say (some follow the system's accent).
        Look look;
        switch (item)
        {
        case Item::Background:
            look.color = theme.background;
            break;
        case Item::Text:
            look.color = theme.style(StyleId::Default).foreground;
            break;
        case Item::LineNumbers:
            look.color = dark ? 0xFF858585u : 0xFF6E7681u;
            break;
        case Item::CurrentLine:
            look.color = dark ? 0x0FFFFFFFu : 0x0F000000u;
            break;
        case Item::Selection:
            look.color = dark ? 0xFF264F78u : 0xFFADD6FFu;
            break;
        case Item::Occurrence:
            look.color = dark ? 0x290078D4u : 0x1F0078D4u;
            break;
        case Item::ErrorSquiggle:
            look.color = theme.problemUnderline;
            break;
        case Item::WarningSquiggle:
            look.color = dark ? 0xFF6CC070u : 0xFF2E8B2Eu;
            break;
        case Item::Inactive:
            look.color = dark ? 0x12FFFFFFu : 0x0F000000u;
            break;
        default:
            break;
        }
        return look;
    }

    EditorAppearance::Look EditorAppearance::resolve(const std::string& language, bool dark, Item item, Source* from) const
    {
        if (language != kAll)
        {
            if (const std::optional<Look> look = own(language, dark, item))
            {
                if (from != nullptr)
                {
                    *from = Source::Own;
                }
                return *look;
            }
        }
        if (const std::optional<Look> look = own(kAll, dark, item))
        {
            if (from != nullptr)
            {
                *from = language == kAll ? Source::Own : Source::All;
            }
            return *look;
        }
        const bool semantic = info(item).group == Group::Semantic && !hasBuiltIn(item);
        if (from != nullptr)
        {
            *from = semantic ? Source::Lexer : Source::BuiltIn;
        }
        return semantic ? resolve(language, dark, Item::Identifier) : builtIn(dark, item);
    }

    EditorAppearance::Font EditorAppearance::ownFont(const std::string& language) const
    {
        const LanguageData* data = find(language);
        return data == nullptr ? Font() : data->font;
    }

    void EditorAppearance::setFont(const std::string& language, const Font& font)
    {
        languages_[language].font = font;
    }

    EditorAppearance::Font EditorAppearance::resolveFont(const std::string& language, Source* familyFrom, Source* sizeFrom) const
    {
        const Font mine = ownFont(language);
        const Font all = ownFont(kAll);
        const bool isAll = language == kAll;
        Font out;
        Source family = Source::BuiltIn;
        Source size = Source::BuiltIn;
        if (!mine.family.empty())
        {
            out.family = mine.family;
            family = Source::Own;
        }
        else if (!all.family.empty())
        {
            out.family = all.family;
            family = isAll ? Source::Own : Source::All;
        }
        if (mine.size > 0.0)
        {
            out.size = mine.size;
            size = Source::Own;
        }
        else if (all.size > 0.0)
        {
            out.size = all.size;
            size = isAll ? Source::Own : Source::All;
        }
        if (familyFrom != nullptr)
        {
            *familyFrom = family;
        }
        if (sizeFrom != nullptr)
        {
            *sizeFrom = size;
        }
        return out;
    }

    EditorAppearance::Resolved EditorAppearance::resolved(const std::string& language, bool dark) const
    {
        Resolved out;
        out.theme = dark ? lex::Theme::dark() : lex::Theme::light();
        for (const ItemInfo& item : items())
        {
            Source from = Source::BuiltIn;
            const Look look = resolve(language, dark, item.item, &from);
            if (from == Source::Lexer || (from == Source::BuiltIn && item.group != Group::Semantic))
            {
                continue;
            }
            if (item.group == Group::Token)
            {
                lex::TextStyle& style = out.theme.style(item.style);
                style.foreground = look.color;
                style.font = static_cast<std::uint8_t>((look.bold ? lex::FontFlag_Bold : 0) | (look.italic ? lex::FontFlag_Italic : 0) |
                                                       (look.underline ? lex::FontFlag_Underline : 0));
                continue;
            }
            out.parts[item.item] = look;
            if (item.item == Item::Background)
            {
                out.theme.background = look.color;
            }
            else if (item.item == Item::Text)
            {
                out.theme.style(StyleId::Default).foreground = look.color;
            }
            else if (item.item == Item::ErrorSquiggle)
            {
                out.theme.problemUnderline = look.color;
            }
        }
        const Font font = resolveFont(language);
        out.family = font.family;
        out.size = font.size;
        return out;
    }

    std::optional<EditorAppearance::Look> EditorAppearance::semanticLook(const Resolved& look, cpptools::SemanticKind kind, std::uint8_t modifiers)
    {
        std::optional<Look> out;
        const auto kindLook = look.parts.find(static_cast<Item>(static_cast<std::size_t>(Item::SemanticNamespace) + static_cast<std::size_t>(kind)));
        if (kindLook != look.parts.end())
        {
            out = kindLook->second;
        }
        for (std::size_t i = 0; i < cpptools::kSemanticModifierCount; ++i)
        {
            const auto over = (modifiers & (1u << i)) != 0
                ? look.parts.find(static_cast<Item>(static_cast<std::size_t>(Item::SemanticDeclaration) + i)) : look.parts.end();
            if (over != look.parts.end())
            {
                const Look under = out.value_or(Look());
                out = over->second;
                out->bold = out->bold || under.bold;
                out->italic = out->italic || under.italic;
                out->underline = out->underline || under.underline;
            }
        }
        return out;
    }

    std::vector<std::string> EditorAppearance::semanticStyles(const Resolved& look)
    {
        std::vector<std::string> names(kSemanticIndexes);
        const auto isSet = [&look](std::size_t item) { return look.parts.find(static_cast<Item>(item)) != look.parts.end(); };
        for (std::size_t index = 0; index < names.size(); ++index)
        {
            // Only what has a look is named, so those that look alike share a style.
            const std::size_t kind = static_cast<std::size_t>(Item::SemanticNamespace) + (index >> cpptools::kSemanticModifierCount);
            std::string name = isSet(kind) ? std::string(".") + info(static_cast<Item>(kind)).key : std::string();
            for (std::size_t i = 0; i < cpptools::kSemanticModifierCount; ++i)
            {
                const std::size_t modifier = static_cast<std::size_t>(Item::SemanticDeclaration) + i;
                if ((index & (std::size_t(1) << i)) != 0 && isSet(modifier))
                {
                    name += std::string(".") + info(static_cast<Item>(modifier)).key;
                }
            }
            names[index] = name.empty() ? name : name.substr(1);
        }
        return names;
    }

    std::string EditorAppearance::signature(const std::string& language, bool dark) const
    {
        std::string out = dark ? "dark" : "light";
        for (const ItemInfo& item : items())
        {
            Source from = Source::BuiltIn;
            const Look look = resolve(language, dark, item.item, &from);
            out += from == Source::BuiltIn || from == Source::Lexer ? std::string("|-") : "|" + formatLook(look);
        }
        const Font font = resolveFont(language);
        return out + "|" + font.family + "|" + formatSize(font.size);
    }

    std::vector<std::pair<std::string, std::optional<std::wstring>>> EditorAppearance::changesFrom(const EditorAppearance& saved) const
    {
        std::vector<std::pair<std::string, std::optional<std::wstring>>> out;
        std::vector<std::string> names;
        for (const auto& entry : languages_)
        {
            names.push_back(entry.first);
        }
        for (const auto& entry : saved.languages_)
        {
            if (languages_.find(entry.first) == languages_.end())
            {
                names.push_back(entry.first);
            }
        }
        for (const std::string& language : names)
        {
            const std::string base = std::string(kKeyPrefix) + language + ".";
            const Font mine = ownFont(language);
            const Font before = saved.ownFont(language);
            if (mine.family != before.family)
            {
                out.emplace_back(base + "font.family", mine.family.empty() ? std::nullopt : std::optional<std::wstring>(quoted(mine.family)));
            }
            if (mine.size != before.size)
            {
                out.emplace_back(base + "font.size", mine.size <= 0.0 ? std::nullopt : std::optional<std::wstring>(newui::utf8ToWide(formatSize(mine.size))));
            }
            for (const bool dark : { true, false })
            {
                for (const ItemInfo& item : items())
                {
                    const std::optional<Look> now = own(language, dark, item.item);
                    const std::optional<Look> then = saved.own(language, dark, item.item);
                    if (now != then)
                    {
                        out.emplace_back(base + themeKey(dark) + "." + item.key,
                                         now ? std::optional<std::wstring>(quoted(formatLook(*now))) : std::nullopt);
                    }
                }
            }
        }
        return out;
    }

    bool EditorAppearance::operator==(const EditorAppearance& other) const
    {
        // Empty entries count as missing.
        const auto same = [](const EditorAppearance& a, const EditorAppearance& b) {
            for (const auto& [language, data] : a.languages_)
            {
                const LanguageData* theirs = b.find(language);
                const LanguageData none;
                if (!(data == (theirs != nullptr ? *theirs : none)))
                {
                    return false;
                }
            }
            return true;
        };
        return same(*this, other) && same(other, *this);
    }
}
