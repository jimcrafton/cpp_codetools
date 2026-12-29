#include "FontsColorsPage.h"

#include <ColorEditorDialog.h>
#include <CppHighlight.h>
#include <HighlightController.h>

#include <newui/bundle.h>
#include <newui/fontmanager.h>
#include <newui/layout.h>
#include <newui/models.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <stdexcept>

namespace codetools
{
    namespace
    {
        using Appearance = CodeToolsVsix::EditorAppearance;
        using Item = Appearance::Item;
        using Source = Appearance::Source;

        // Offered first when installed; any other installed family whose name says it is for code follows.
        constexpr const char* kCodeFonts[] = { "Cascadia Mono", "Cascadia Code", "Consolas", "Fira Code", "JetBrains Mono",
                                               "Source Code Pro", "Lucida Console", "Courier New" };

        std::string sourceText(Source from, const std::string& languageTitle)
        {
            switch (from)
            {
            case Source::Own:
                return "Set for " + languageTitle;
            case Source::All:
                return "From All languages";
            case Source::Lexer:
                return "Not set: looks as if its meaning weren't known";
            default:
                return "Built in";
            }
        }
    }

    FontsColorsPage::FontsColorsPage()
    {
        setName("fontsColorsPage");
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        model_ = createOwned<FontsColorsModel>();
        newui::View* loaded = newui::Bundle::instance().loadView("fontscolors");
        auto* content = dynamic_cast<newui::SubView*>(loaded);
        if (content == nullptr)
        {
            if (loaded != nullptr)
            {
                loaded->free();
            }
            throw std::runtime_error("FontsColorsPage::FontsColorsPage: fontscolors.newui did not load");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        wire();
        model_->onChanged.add(this, &FontsColorsPage::handleChanged);
        model_->setDark(newui::UIColorManager::isDarkMode());
        model_->load(Appearance::fromSettings(CodeToolsVsix::Settings::instance()));
    }

    void FontsColorsPage::wire()
    {
        languages_ = findView<newui::SegmentedControl>("fcLanguages");
        theme_ = findView<newui::SegmentedControl>("fcTheme");
        family_ = findView<newui::DropDownList>("fcFontFamily");
        size_ = findView<newui::TextField>("fcFontSize");
        fontSource_ = findView<newui::Label>("fcFontSource");
        fontReset_ = findView<newui::Label>("fcFontReset");
        items_ = findView<newui::TreeView>("fcItems");
        itemTitle_ = findView<newui::Label>("fcItemTitle");
        swatch_ = findView<newui::SubView>("fcSwatch");
        hex_ = findView<newui::TextField>("fcHex");
        moreColors_ = findView<newui::Button>("fcMoreColors");
        itemSource_ = findView<newui::Label>("fcItemSource");
        fontStyleRow_ = findView<newui::SubView>("fcFontStyleRow");
        bold_ = findView<newui::Toggle>("fcBold");
        italic_ = findView<newui::Toggle>("fcItalic");
        underline_ = findView<newui::Toggle>("fcUnderline");
        itemReset_ = findView<newui::Label>("fcItemReset");
        resetLanguage_ = findView<newui::Label>("fcResetLanguage");
        count_ = findView<newui::Label>("fcCount");
        previewScroll_ = findView<newui::ScrollView>("fcPreviewScroll");
        if (languages_ == nullptr || theme_ == nullptr || family_ == nullptr || size_ == nullptr || fontSource_ == nullptr ||
            fontReset_ == nullptr || items_ == nullptr || itemTitle_ == nullptr || swatch_ == nullptr || hex_ == nullptr ||
            moreColors_ == nullptr || itemSource_ == nullptr || fontStyleRow_ == nullptr || bold_ == nullptr || italic_ == nullptr ||
            underline_ == nullptr || itemReset_ == nullptr || resetLanguage_ == nullptr || count_ == nullptr || previewScroll_ == nullptr)
        {
            throw std::runtime_error("FontsColorsPage::wire: fontscolors.newui is missing a view");
        }

        std::vector<std::string> segments;
        for (const Appearance::Language& language : Appearance::languages())
        {
            segments.push_back(language.title);
        }
        languages_->setSegments(segments);
        languages_->onSelectionChanged.add([this](newui::SegmentedControl& control) {
            const std::vector<Appearance::Language>& all = Appearance::languages();
            if (!filling_ && control.selectedIndex() < all.size())
            {
                model_->setLanguage(all[control.selectedIndex()].id);
            }
            return newui::SyncReturn::Handled;
        });
        theme_->onSelectionChanged.add([this](newui::SegmentedControl& control) {
            if (!filling_)
            {
                model_->setDark(control.selectedIndex() == 0);
            }
            return newui::SyncReturn::Handled;
        });

        fillFonts();
        family_->onSelectionChanged.add([this](newui::DropDownList&) {
            if (!filling_)
            {
                editFont();
            }
            return newui::SyncReturn::Handled;
        });
        size_->model().onChanged.add([this](newui::Model&) {
            if (!filling_)
            {
                editFont();
            }
            return newui::SyncReturn::Handled;
        });
        fontReset_->setHotLink(true);
        fontReset_->onLinkClicked.add([this](newui::Label&) {
            model_->setFont(Appearance::Font());
            return newui::SyncReturn::Handled;
        });

        fillItems();
        items_->onSelectionChanged.add([this](newui::TreeView& tree) {
            const std::optional<std::vector<std::size_t>> path = tree.selectedPath();
            if (filling_ || !path || path->size() != 2)
            {
                return newui::SyncReturn::Handled;
            }
            std::size_t row = 0;   // {group, row}
            for (const Appearance::ItemInfo& item : Appearance::items())
            {
                if (static_cast<std::size_t>(item.group) == (*path)[0] && row++ == (*path)[1])
                {
                    model_->setItem(item.item);
                    break;
                }
            }
            return newui::SyncReturn::Handled;
        });

        hex_->model().onChanged.add([this](newui::Model&) {
            if (!filling_)
            {
                editHex();
            }
            return newui::SyncReturn::Handled;
        });
        moreColors_->onClick.add([this](newui::Control&) {
            editColor();
            return newui::SyncReturn::Handled;
        });
        for (newui::Toggle* toggle : { bold_, italic_, underline_ })
        {
            toggle->onCheckedChanged.add([this](newui::Toggle&) {
                if (!filling_)
                {
                    editFontStyle();
                }
                return newui::SyncReturn::Handled;
            });
        }
        itemReset_->setHotLink(true);
        itemReset_->onLinkClicked.add([this](newui::Label&) {
            model_->setLook(std::nullopt);
            return newui::SyncReturn::Handled;
        });
        resetLanguage_->setHotLink(true);
        resetLanguage_->onLinkClicked.add([this](newui::Label&) {
            model_->resetLanguage();
            return newui::SyncReturn::Handled;
        });

        auto* preview = new newui::TextFoldingControl();
        preview->setName("fcPreview");
        preview->setVisible(true);
        preview->setHighlightsCurrentLine(true);
        preview->setWordWrap(false);
        previewScroll_->addChild(preview);
        previewScroll_->vBar()->useFluentStyle(true);
        previewScroll_->hBar()->useFluentStyle(true);
        preview_ = preview;
    }

    void FontsColorsPage::fillItems()
    {
        auto* tree = new newui::StringTreeModel();
        // In Appearance::Group's order.
        for (const auto& [group, title] : { std::make_pair(Appearance::Group::Token, "Code"), std::make_pair(Appearance::Group::Part, "Editor"),
                                            std::make_pair(Appearance::Group::Semantic, "Names (C++, bob)") })
        {
            tree->rows().push_back(newui::TreeRow{ 0, title });
            for (const Appearance::ItemInfo& item : Appearance::items())
            {
                if (item.group == group)
                {
                    tree->rows().push_back(newui::TreeRow{ 1, item.title });
                }
            }
        }
        items_->setModel(tree);   // adopted
        items_->controller().setExpanded(std::vector<std::size_t>{ 0 }, true);
        items_->controller().setExpanded(std::vector<std::size_t>{ 1 }, true);
        items_->controller().setExpanded(std::vector<std::size_t>{ 2 }, true);
    }

    void FontsColorsPage::fillFonts()
    {
        fonts_.clear();
        for (const char* name : kCodeFonts)
        {
            if (newui::FontManager::isAvailable(name))
            {
                fonts_.push_back(name);
            }
        }
        for (const newui::SystemFontInfo& font : newui::FontManager::listFonts())
        {
            const bool forCode = font.name.find("Mono") != std::string::npos || font.name.find("Code") != std::string::npos ||
                                 font.name.find("Console") != std::string::npos;
            if (forCode && std::find(fonts_.begin(), fonts_.end(), font.name) == fonts_.end())
            {
                fonts_.push_back(font.name);
            }
        }
        auto* list = new newui::StringListModel();
        list->addItem("Default");
        for (const std::string& name : fonts_)
        {
            list->addItem(name);
        }
        family_->setModel(list);   // adopted
    }

    newui::SyncReturn FontsColorsPage::handleChanged(newui::Model&)
    {
        refresh();
        return newui::SyncReturn::Handled;
    }

    std::string FontsColorsPage::languageTitle() const
    {
        for (const Appearance::Language& language : Appearance::languages())
        {
            if (model_->language() == language.id)
            {
                return language.title;
            }
        }
        return model_->language();
    }

    void FontsColorsPage::refresh()
    {
        filling_ = true;
        const std::string language = model_->language();
        const bool isAll = language == Appearance::kAll;
        const std::string title = languageTitle();
        const Appearance& edited = model_->edited();

        const std::vector<Appearance::Language>& all = Appearance::languages();
        for (std::size_t i = 0; i < all.size(); ++i)
        {
            if (language == all[i].id && languages_->selectedIndex() != i)
            {
                languages_->setSelectedIndex(i);
            }
        }
        if (theme_->selectedIndex() != (model_->dark() ? 0u : 1u))
        {
            theme_->setSelectedIndex(model_->dark() ? 0 : 1);
        }

        // The font row shows what the language sets, else (muted) where the font in use comes from.
        Source familyFrom = Source::BuiltIn;
        Source sizeFrom = Source::BuiltIn;
        const Appearance::Font used = edited.resolveFont(language, &familyFrom, &sizeFrom);
        const Appearance::Font own = edited.ownFont(language);
        std::optional<std::size_t> familyIndex = 0;
        for (std::size_t i = 0; i < fonts_.size(); ++i)
        {
            if (fonts_[i] == own.family)
            {
                familyIndex = i + 1;
            }
        }
        if (family_->selectedIndex() != familyIndex)
        {
            family_->setSelectedIndex(familyIndex);
        }
        char sizeBuffer[32] = "";
        if (own.size > 0.0)
        {
            std::snprintf(sizeBuffer, sizeof(sizeBuffer), "%g", own.size);
        }
        if (newui::utf16ToUtf8(size_->text()) != sizeBuffer)
        {
            size_->setText(newui::utf8ToUtf16(sizeBuffer));
        }
        std::string fontNote;
        if (own.family.empty() || own.size <= 0.0)
        {
            char usedSize[32];
            std::snprintf(usedSize, sizeof(usedSize), "%g", used.size > 0.0 ? used.size : Appearance::kBuiltInFontSize);
            const std::string family = used.family.empty() ? "the default font" : used.family;
            const Source from = own.family.empty() ? familyFrom : sizeFrom;
            fontNote = "In use: " + family + ", " + usedSize + " pt (" + (from == Source::All ? "from All languages" : "built in") + ")";
        }
        fontSource_->setText(fontNote);
        fontReset_->setVisible(!own.family.empty() || own.size > 0.0);

        // The item.
        const Item item = model_->item();
        const Appearance::ItemInfo& info = Appearance::info(item);
        std::vector<std::size_t> path{ static_cast<std::size_t>(info.group), 0 };
        for (const Appearance::ItemInfo& other : Appearance::items())
        {
            if (other.item == item)
            {
                break;
            }
            if (other.group == info.group)
            {
                ++path[1];
            }
        }
        if (items_->selectedPath() != path)
        {
            items_->setSelectedPath(path);
        }
        itemTitle_->setText(info.title);
        Source from = Source::BuiltIn;
        const Appearance::Look look = model_->look(&from);
        swatch_->style().setBackgroundColor(CodeToolsVsix::colorFromArgb(look.color));
        swatch_->redraw();
        const std::string hex = Appearance::formatLook(Appearance::Look{ look.color });
        if (newui::utf16ToUtf8(hex_->text()) != hex)
        {
            hex_->setText(newui::utf8ToUtf16(hex));
        }
        itemSource_->setText(sourceText(from, title));
        for (newui::Toggle* toggle : { bold_, italic_, underline_ })
        {
            toggle->setEnabled(info.fontStyle);
        }
        bold_->setChecked(look.bold);
        italic_->setChecked(look.italic);
        underline_->setChecked(look.underline);
        const bool ownsItem = model_->ownLook().has_value();
        itemReset_->setText(ownsItem ? (!isAll ? "Reset to All languages" : !Appearance::hasBuiltIn(item) ? "Reset to not set" : "Reset to built in") : "");
        itemReset_->setVisible(ownsItem);

        const std::size_t owned = edited.ownCount(language, model_->dark());
        resetLanguage_->setText(isAll ? "Reset All languages to built in" : "Reset " + title + " to All languages");
        resetLanguage_->setVisible(owned > 0 || !own.family.empty() || own.size > 0.0);
        const std::size_t pending = model_->changes().size();
        std::string countText = std::to_string(owned) + (owned == 1 ? " color" : " colors") + " set for " + title + ", " +
                                (model_->dark() ? "dark" : "light");
        if (pending > 0)
        {
            countText += "; " + std::to_string(pending) + " not applied";
        }
        count_->setText(countText);
        filling_ = false;
        refreshPreview();
        updateLayout();
        redraw();
    }

    std::wstring FontsColorsPage::sampleFor(const std::string& language)
    {
        if (language == "bob")
        {
            return L"# Totals the items in a basket.\n"
                   L"program shop, 1.0.0\n"
                   L"{\n"
                   L"    class Item {\n"
                   L"        public { price: int64 := 0; taxed: bool := true; }\n"
                   L"        msg cost -> int64 { return price * 2; }\n"
                   L"    }\n"
                   L"    msg main: (args: array) -> int32 { item: Item; total := item cost; return total asInt32; }\n"
                   L"}\n";
        }
        if (language == "cmake")
        {
            return L"# Builds the shop.\n"
                   L"cmake_minimum_required(VERSION 3.20)\n"
                   L"project(shop LANGUAGES CXX)\n"
                   L"set(SOURCES main.cpp item.cpp)\n"
                   L"if(WIN32)\n"
                   L"    add_compile_definitions(UNICODE \"SHOP_NAME=\\\"shop\\\"\")\n"
                   L"endif()\n"
                   L"add_executable(shop ${SOURCES})\n";
        }
        if (language == "text")
        {
            return L"Shopping list\n"
                   L"\n"
                   L"- apples, 6\n"
                   L"- bread\n"
                   L"- milk (2 litres)\n";
        }
        return L"#include <vector>\n"
               L"\n"
               L"// Totals the items in a basket.\n"
               L"namespace shop\n"
               L"{\n"
               L"    struct Item { int price = 0; bool taxed = true; };\n"
               L"\n"
               L"    int total(const std::vector<Item>& items)\n"
               L"    {\n"
               L"        int sum = 0;\n"
               L"        for (const Item& item : items) {\n"
               L"            sum += item.price * 2;\n"
               L"        }\n"
               L"        return sum + \"oops\";\n"
               L"    }\n"
               L"}\n"
               L"#if 0\n"
               L"int unused = 1;\n"
               L"#endif\n";
    }

    void FontsColorsPage::refreshPreview()
    {
        const std::string language = model_->language();
        const Appearance::Resolved look = model_->edited().resolved(language, model_->dark());
        const std::wstring text = sampleFor(language);
        if (newui::toWideString(preview_->model().text()) != text)
        {
            preview_->inputTraits().setReadOnly(false);
            preview_->model().clear();
            preview_->model().insert(0, newui::fromWide(text));
            preview_->inputTraits().setReadOnly(true);
        }
        CodeToolsVsix::HighlightResult result = language == "bob"     ? CodeToolsVsix::analyzeBob(text)
                                                : language == "cmake" ? CodeToolsVsix::analyzeCMake(text)
                                                : language == "text"  ? CodeToolsVsix::analyzePlainText(text)
                                                                      : CodeToolsVsix::analyzeCpp(text);
        // What the editor marks besides the tokens: other uses of a name, a problem and a warning, skipped code.
        std::vector<newui::text::TextStyleRange> ranges = std::move(result.ranges);
        const auto mark = [&](const std::wstring& what, const char* style, bool everyUse) {
            std::size_t at = text.find(what);
            while (at != std::wstring::npos)
            {
                ranges.push_back({ at, what.size(), style });
                if (!everyUse)
                {
                    break;
                }
                at = text.find(what, at + what.size());
            }
        };
        // The parse isn't run for it: what the names in the sample are, its declarations first. They start at `code`, after
        // the comments.
        using Kind = cpptools::SemanticKind;
        const std::vector<std::string> styles = Appearance::semanticStyles(look);
        const std::size_t code = text.find(language == "bob" ? L"program" : L"namespace");
        const auto name = [&](const std::wstring& what, Kind kind, std::uint8_t modifiers) {
            std::uint8_t declaration = cpptools::SemanticDeclaration;
            for (std::size_t at = text.find(what); at != std::wstring::npos; at = text.find(what, at + what.size()))
            {
                const auto isWord = [&text](std::size_t i) { return i < text.size() && (std::iswalnum(text[i]) != 0 || text[i] == L'_'); };
                if (at < code || (at > 0 && isWord(at - 1)) || isWord(at + what.size()))
                {
                    continue;
                }
                const std::string& style = styles[Appearance::semanticIndex(kind, modifiers | declaration)];
                if (!style.empty())
                {
                    ranges.push_back({ at, what.size(), style });
                }
                declaration = 0;
            }
        };
        if (language == "cpp" || language == Appearance::kAll)
        {
            name(L"shop", Kind::Namespace, 0);
            name(L"Item", Kind::Class, 0);
            name(L"vector", Kind::Class, 0);
            name(L"price", Kind::Field, 0);
            name(L"taxed", Kind::Field, 0);
            name(L"total", Kind::Function, 0);
            name(L"items", Kind::Parameter, cpptools::SemanticReadonly);
            name(L"item", Kind::Local, cpptools::SemanticReadonly);
            name(L"sum", Kind::Local, 0);
            mark(L"sum", CodeToolsVsix::kOccurrenceStyleName, true);
            mark(L"\"oops\"", CodeToolsVsix::kProblemStyleName, false);
            mark(L"taxed", CodeToolsVsix::kWarningStyleName, false);
            mark(L"int unused = 1;\n", CodeToolsVsix::kInactiveStyleName, false);
        }
        else if (language == "bob")
        {
            name(L"shop", Kind::Namespace, 0);
            name(L"Item", Kind::Class, 0);
            name(L"price", Kind::Field, 0);
            name(L"taxed", Kind::Field, 0);
            name(L"cost", Kind::Method, 0);
            name(L"args", Kind::Parameter, cpptools::SemanticReadonly);
            name(L"item", Kind::Local, 0);
            name(L"total", Kind::Local, 0);
            mark(L"total", CodeToolsVsix::kOccurrenceStyleName, true);
            mark(L"taxed", CodeToolsVsix::kWarningStyleName, false);
        }
        preview_->setStyleSheet(CodeToolsVsix::highlightStyleSheet(look).release());   // adopted; the last one is freed
        preview_->setStyledRanges(std::move(ranges));
        CodeToolsVsix::applyEditorLook(*preview_, look);
        const newui::Rect client = previewScroll_->getClientBounds();
        preview_->setBounds(newui::Rect(0.0f, 0.0f, client.width(), client.height()));
    }

    void FontsColorsPage::editColor()
    {
        CodeToolsVsix::ColorEditorDialog dialog;
        Appearance::Look look = model_->look();
        dialog.setColor(CodeToolsVsix::colorFromArgb(look.color));
        if (dialog.showModal(this) == newui::DialogResult::Ok)
        {
            look.color = CodeToolsVsix::argbFromColor(dialog.color());
            model_->setLook(look);
        }
    }

    void FontsColorsPage::editHex()
    {
        const std::optional<Appearance::Look> parsed = Appearance::parseLook(newui::utf16ToUtf8(hex_->text()));
        if (!parsed)
        {
            return;   // half typed
        }
        Appearance::Look look = model_->look();
        if (look.color != parsed->color)
        {
            look.color = parsed->color;
            model_->setLook(look);
        }
    }

    void FontsColorsPage::editFontStyle()
    {
        Appearance::Look look = model_->look();
        look.bold = bold_->isChecked();
        look.italic = italic_->isChecked();
        look.underline = underline_->isChecked();
        model_->setLook(look);
    }

    void FontsColorsPage::editFont()
    {
        Appearance::Font font;
        const std::optional<std::size_t> index = family_->selectedIndex();
        if (index && *index > 0 && *index <= fonts_.size())
        {
            font.family = fonts_[*index - 1];
        }
        const std::string sizeText = newui::utf16ToUtf8(size_->text());
        if (!sizeText.empty())
        {
            try
            {
                const double size = std::stod(sizeText);
                if (size < Appearance::kMinFontSize || size > Appearance::kMaxFontSize)
                {
                    return;   // not yet a size
                }
                font.size = size;
            }
            catch (const std::exception&)
            {
                return;
            }
        }
        model_->setFont(font);
    }
}
