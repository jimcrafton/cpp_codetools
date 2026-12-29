// EditorAppearance (Options > Fonts and Colors): the look text, inheritance (language, All languages, built in), reading
// it from Settings, what to write back, and the editor drawing with it.

#include "../3rdparty/newui/unittests/testowner.h"
#include "../extension/NativeEditControls/EditorAppearance.h"
#include "../extension/NativeEditControls/HighlightController.h"
#include "../extension/NativeEditControls/Settings.h"

#include <newui/rootview.h>
#include <newui/textfolding.h>
#include <newui/uicolormanager.h>
#include <newui/viewstyle.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <set>

using CodeToolsVsix::EditorAppearance;
using CodeToolsVsix::Settings;
using Item = EditorAppearance::Item;
using Look = EditorAppearance::Look;
using Source = EditorAppearance::Source;

namespace
{
    // Sets appearance keys in Settings for one test and takes them away after.
    class AppearanceKeys
    {
    public:
        void set(const std::string& key, const std::wstring& value)
        {
            keys_.push_back(std::string(EditorAppearance::kKeyPrefix) + key);
            Settings::instance().set(keys_.back(), value);
        }
        ~AppearanceKeys()
        {
            for (const std::string& key : keys_)
            {
                Settings::instance().reset(key);
            }
        }

    private:
        std::vector<std::string> keys_;
    };
}

TEST(EditorAppearance, ALookIsAColorThenItsFontStyles)
{
    const std::optional<Look> look = EditorAppearance::parseLook("#569cd6 Bold italic");
    ASSERT_TRUE(look);
    EXPECT_EQ(look->color, 0xFF569CD6u);
    EXPECT_TRUE(look->bold);
    EXPECT_TRUE(look->italic);
    EXPECT_FALSE(look->underline);
    EXPECT_EQ(EditorAppearance::formatLook(*look), "#569CD6 bold italic");

    const std::optional<Look> translucent = EditorAppearance::parseLook("#11223380");
    ASSERT_TRUE(translucent);
    EXPECT_EQ(translucent->color, 0x80112233u);
    EXPECT_EQ(EditorAppearance::formatLook(*translucent), "#11223380");

    for (const char* bad : { "", "569CD6", "#12345", "#zzzzzz", "#112233 heavy", "#1122334455" })
    {
        EXPECT_FALSE(EditorAppearance::parseLook(bad)) << bad;
    }
}

TEST(EditorAppearance, ALanguageTakesWhatItDoesNotSetFromAllLanguagesThenTheBuiltInScheme)
{
    EditorAppearance appearance;
    const Look builtIn = EditorAppearance::builtIn(true, Item::Keyword);
    EXPECT_EQ(builtIn.color, lex::Theme::dark().style(lex::StyleId::Keyword).foreground);

    Source from = Source::Own;
    EXPECT_EQ(appearance.resolve("cpp", true, Item::Keyword, &from), builtIn);
    EXPECT_EQ(from, Source::BuiltIn);

    appearance.set(EditorAppearance::kAll, true, Item::Keyword, Look{ 0xFF112233u, true });
    EXPECT_EQ(appearance.resolve("cpp", true, Item::Keyword, &from).color, 0xFF112233u);
    EXPECT_EQ(from, Source::All);
    EXPECT_EQ(appearance.resolve(EditorAppearance::kAll, true, Item::Keyword, &from).color, 0xFF112233u);
    EXPECT_EQ(from, Source::Own);
    EXPECT_EQ(appearance.resolve("cpp", false, Item::Keyword, &from), EditorAppearance::builtIn(false, Item::Keyword))
        << "the light theme has its own colors";

    appearance.set("cpp", true, Item::Keyword, Look{ 0xFF445566u });
    EXPECT_EQ(appearance.resolve("cpp", true, Item::Keyword, &from).color, 0xFF445566u);
    EXPECT_EQ(from, Source::Own);
    EXPECT_EQ(appearance.resolve("bob", true, Item::Keyword).color, 0xFF112233u) << "bob still takes All languages'";

    const EditorAppearance::Resolved cpp = appearance.resolved("cpp", true);
    EXPECT_EQ(cpp.theme.style(lex::StyleId::Keyword).foreground, 0xFF445566u);
    EXPECT_EQ(cpp.theme.style(lex::StyleId::Keyword).font, lex::FontFlag_None);
    const EditorAppearance::Resolved bob = appearance.resolved("bob", true);
    EXPECT_EQ(bob.theme.style(lex::StyleId::Keyword).font, lex::FontFlag_Bold);
    EXPECT_TRUE(std::none_of(cpp.parts.begin(), cpp.parts.end(), [](const auto& part) {
        return EditorAppearance::info(part.first).group == EditorAppearance::Group::Part;
    })) << "a part nobody set keeps the editor's default";

    appearance.setFont(EditorAppearance::kAll, { "Consolas", 12.0 });
    appearance.setFont("cpp", { "", 9.0 });
    Source familyFrom = Source::BuiltIn;
    Source sizeFrom = Source::BuiltIn;
    const EditorAppearance::Font font = appearance.resolveFont("cpp", &familyFrom, &sizeFrom);
    EXPECT_EQ(font.family, "Consolas");
    EXPECT_EQ(familyFrom, Source::All);
    EXPECT_EQ(font.size, 9.0);
    EXPECT_EQ(sizeFrom, Source::Own);
    EXPECT_NE(appearance.signature("cpp", true), appearance.signature("bob", true));
    EXPECT_NE(appearance.signature("cpp", true), appearance.signature("cpp", false));
}

TEST(EditorAppearance, ReadsTheAppearanceKeysFromSettings)
{
    AppearanceKeys keys;
    keys.set("all.dark.comment", L"#00FF00 italic");
    keys.set("cpp.dark.keyword", L"#FF0000 bold underline");
    keys.set("cpp.dark.background", L"#101010 bold");   // a part: font styles don't apply
    keys.set("cpp.light.nonsense", L"#FF0000");
    keys.set("cpp.dark.string", L"red");
    keys.set("cpp.font.family", L"Consolas");
    keys.set("cpp.font.size", L"11.500000");
    keys.set("bob.font.size", L"400");

    const EditorAppearance appearance = EditorAppearance::fromSettings(Settings::instance());
    EXPECT_EQ(appearance.own(EditorAppearance::kAll, true, Item::Comment), (Look{ 0xFF00FF00u, false, true }));
    EXPECT_EQ(appearance.own("cpp", true, Item::Keyword), (Look{ 0xFFFF0000u, true, false, true }));
    EXPECT_EQ(appearance.own("cpp", true, Item::Background), (Look{ 0xFF101010u }));
    EXPECT_FALSE(appearance.own("cpp", true, Item::String)) << "not a look";
    EXPECT_EQ(appearance.ownCount("cpp", false), 0u);
    EXPECT_EQ(appearance.ownFont("cpp"), (EditorAppearance::Font{ "Consolas", 11.5 }));
    EXPECT_EQ(appearance.ownFont("bob").size, 0.0) << "out of range";

    const EditorAppearance::Resolved cpp = appearance.resolved("cpp", true);
    EXPECT_EQ(cpp.theme.background, 0xFF101010u);
    ASSERT_EQ(cpp.parts.count(Item::Background), 1u);
    EXPECT_EQ(cpp.theme.style(lex::StyleId::Comment).foreground, 0xFF00FF00u);
}

TEST(EditorAppearance, ListsTheKeysToWriteAndToRemove)
{
    EditorAppearance saved;
    saved.set("cpp", true, Item::Keyword, Look{ 0xFF112233u });
    saved.setFont("bob", { "Consolas", 0.0 });

    EditorAppearance edited = saved;
    EXPECT_TRUE(edited.changesFrom(saved).empty());
    EXPECT_EQ(edited, saved);
    edited.set("cpp", true, Item::Keyword, std::nullopt);
    edited.set(EditorAppearance::kAll, false, Item::Selection, Look{ 0x40FF0000u });
    edited.setFont("bob", { "", 12.0 });
    EXPECT_NE(edited, saved);

    const auto changes = edited.changesFrom(saved);
    const auto find = [&changes](const std::string& key) -> const std::optional<std::wstring>* {
        for (const auto& change : changes)
        {
            if (change.first == key)
            {
                return &change.second;
            }
        }
        return nullptr;
    };
    ASSERT_EQ(changes.size(), 4u);
    ASSERT_TRUE(find("CodeTools.appearance.cpp.dark.keyword"));
    EXPECT_FALSE(*find("CodeTools.appearance.cpp.dark.keyword")) << "removed";
    ASSERT_TRUE(find("CodeTools.appearance.all.light.selection"));
    EXPECT_EQ(*find("CodeTools.appearance.all.light.selection"), std::optional<std::wstring>(L"\"#FF000040\""));
    ASSERT_TRUE(find("CodeTools.appearance.bob.font.family"));
    EXPECT_FALSE(*find("CodeTools.appearance.bob.font.family"));
    ASSERT_TRUE(find("CodeTools.appearance.bob.font.size"));
    EXPECT_EQ(*find("CodeTools.appearance.bob.font.size"), std::optional<std::wstring>(L"12"));

    edited.set("cpp", true, Item::Comment, Look{ 0xFF000000u });
    edited.clear("cpp", true);
    EXPECT_EQ(edited.ownCount("cpp", true), 0u);
}

TEST(EditorAppearance, TheStyleSheetUsesTheTokenLooksAndTheMarkedParts)
{
    EditorAppearance appearance;
    appearance.set("cpp", true, Item::Keyword, Look{ 0xFF123456u, true, false, true });
    appearance.set("cpp", true, Item::Occurrence, Look{ 0x40ABCDEFu });
    appearance.set("cpp", true, Item::WarningSquiggle, Look{ 0xFFFFAA00u });
    const auto sheet = CodeToolsVsix::highlightStyleSheet(appearance.resolved("cpp", true));

    const newui::TextStyle* keyword = sheet->style("keyword");
    ASSERT_NE(keyword, nullptr);
    EXPECT_EQ(CodeToolsVsix::argbFromColor(keyword->color()), 0xFF123456u);
    EXPECT_TRUE(keyword->isBold());
    EXPECT_TRUE(keyword->isUnderline());
    EXPECT_EQ(CodeToolsVsix::argbFromColor(sheet->style(CodeToolsVsix::kOccurrenceStyleName)->backgroundColor()), 0x40ABCDEFu);
    EXPECT_EQ(CodeToolsVsix::argbFromColor(sheet->style(CodeToolsVsix::kWarningStyleName)->decorationColor()), 0xFFFFAA00u);
}

// Real pixels: the background and gutter take the set background color, and go back to the default when it is unset.
TEST(EditorAppearance, TheEditorPaintsTheBackgroundItIsGiven)
{
    TestOwner owner;
    auto* root = owner.make<newui::RootView>(nullptr, newui::Rect(0, 0, 400, 200), "appearanceRoot");
    auto* control = new newui::TextFoldingControl();
    control->setVisible(true);
    root->addChild(control);
    control->setBounds(newui::Rect(0, 0, 400, 200));
    control->setText(u"int x = 1;\n");

    const auto pixelAt = [&](int x, int y) {
        BLImage image(400, 200, BL_FORMAT_PRGB32);
        BLContext ctx(image);
        ctx.clear_all();
        root->paintChildren(ctx);
        ctx.end();
        BLImageData data;
        image.get_data(&data);
        return static_cast<const std::uint32_t*>(data.pixel_data)[y * (data.stride / 4) + x];
    };

    EditorAppearance appearance;
    appearance.set("cpp", true, Item::Background, Look{ 0xFFC81E1Eu });
    CodeToolsVsix::applyEditorLook(*control, appearance.resolved("cpp", true));
    EXPECT_EQ(pixelAt(300, 150), 0xFFC81E1Eu) << "the text area";
    const auto reddish = [](std::uint32_t pixel) { return ((pixel >> 16) & 0xFF) > 0xA0 && ((pixel >> 8) & 0xFF) < 0x40; };
    EXPECT_TRUE(reddish(pixelAt(3, 150))) << "the gutter: the background a little toward the text";

    CodeToolsVsix::applyEditorLook(*control, EditorAppearance().resolved("cpp", true));
    EXPECT_NE(pixelAt(300, 150), 0xFFC81E1Eu);
    EXPECT_FALSE(reddish(pixelAt(3, 150)));
}

TEST(EditorAppearance, ANameByItsMeaningTakesItsModifiersLookThenItsKinds)
{
    using cpptools::SemanticKind;
    EditorAppearance appearance;
    EXPECT_FALSE(EditorAppearance::semanticLook(appearance.resolved("cpp", true), SemanticKind::Local, 0)) << "the lexer's, unless set";
    Source from = Source::Own;
    appearance.resolve("cpp", true, Item::SemanticLocal, &from);
    EXPECT_EQ(from, Source::Lexer);
    appearance.resolve("cpp", true, Item::SemanticField, &from);
    EXPECT_EQ(from, Source::BuiltIn);
    appearance.set("cpp", true, Item::SemanticField, Look{ 0xFF111111u });
    appearance.set("cpp", true, Item::SemanticStatic, Look{ 0xFF222222u, true });
    const EditorAppearance::Resolved look = appearance.resolved("cpp", true);
    const std::vector<std::string> styles = EditorAppearance::semanticStyles(look);
    EXPECT_FALSE(styles[EditorAppearance::semanticIndex(SemanticKind::Field, 0)].empty());
    EXPECT_NE(styles[EditorAppearance::semanticIndex(SemanticKind::Field, cpptools::SemanticStatic)],
              styles[EditorAppearance::semanticIndex(SemanticKind::Field, 0)]);
    EXPECT_TRUE(styles[EditorAppearance::semanticIndex(SemanticKind::Function, 0)].empty());
    EXPECT_EQ(EditorAppearance::semanticLook(look, SemanticKind::Field, 0)->color, 0xFF111111u);
    EXPECT_EQ(EditorAppearance::semanticLook(look, SemanticKind::Field, cpptools::SemanticStatic)->color, 0xFF222222u);
    EXPECT_EQ(EditorAppearance::semanticLook(appearance.resolved("cpp", false), SemanticKind::Field, 0), EditorAppearance::builtIn(false, Item::SemanticField))
        << "that was the dark one";
}

TEST(EditorAppearance, TheNamesBuiltInColorsAreReadableAndApartFromTheTokens)
{
    const auto brightness = [](std::uint32_t color) {   // WCAG relative luminance
        double sum = 0.0;
        const double weights[] = { 0.2126, 0.7152, 0.0722 };
        for (int i = 0; i < 3; ++i)
        {
            const double part = ((color >> (16 - 8 * i)) & 0xFF) / 255.0;
            sum += weights[i] * (part <= 0.04045 ? part / 12.92 : std::pow((part + 0.055) / 1.055, 2.4));
        }
        return sum;
    };
    for (const bool dark : { true, false })
    {
        std::set<std::uint32_t> seen;
        const double background = brightness(EditorAppearance::builtIn(dark, Item::Background).color);
        for (const EditorAppearance::ItemInfo& item : EditorAppearance::items())
        {
            if (item.group == EditorAppearance::Group::Token)
            {
                seen.insert(EditorAppearance::builtIn(dark, item.item).color);
            }
        }
        std::size_t colored = 0;
        for (const EditorAppearance::ItemInfo& item : EditorAppearance::items())
        {
            if (item.group != EditorAppearance::Group::Semantic || !EditorAppearance::hasBuiltIn(item.item))
            {
                continue;
            }
            ++colored;
            const std::uint32_t color = EditorAppearance::builtIn(dark, item.item).color;
            EXPECT_TRUE(seen.insert(color).second) << item.key;
            const double own = brightness(color);
            const double contrast = own > background ? (own + 0.05) / (background + 0.05) : (background + 0.05) / (own + 0.05);
            EXPECT_GE(contrast, 4.5) << item.key << (dark ? " dark" : " light");
        }
        EXPECT_EQ(colored, 4u);
    }
}

TEST(EditorAppearanceLook, CodeOutsideAnEditorHasATextThatShowsOnItsBackground)
{
    const auto brightness = [](const newui::Color& color) { return color.luminosity(); };
    const auto contrast = [&](const CodeToolsVsix::CodeColors& colors) {
        const float a = brightness(colors.background);
        const float b = brightness(colors.text);
        return a > b ? (a + 0.05f) / (b + 0.05f) : (b + 0.05f) / (a + 0.05f);
    };
    for (const bool dark : { false, true })
    {
        newui::UIColorManager::setDarkModeOverride(dark);
        EditorAppearance::Resolved look;
        const CodeToolsVsix::CodeColors plain = CodeToolsVsix::codeColors(look);
        EXPECT_FALSE(plain.text.isNull());
        EXPECT_EQ(brightness(plain.background) < brightness(plain.text), dark);
        EXPECT_GE(contrast(plain), 4.5f) << dark;
        for (const std::uint32_t background : { 0xFFFFFFFFu, 0xFF202020u, 0xFF3060C0u })
        {
            look.parts[Item::Background].color = background;
            EXPECT_GE(contrast(CodeToolsVsix::codeColors(look)), 4.5f) << std::hex << background;
        }
        look.parts[Item::Text].color = 0xFF112233u;
        EXPECT_EQ(CodeToolsVsix::argbFromColor(CodeToolsVsix::codeColors(look).text), 0xFF112233u);
    }
    newui::UIColorManager::setDarkModeOverride(std::nullopt);
}
