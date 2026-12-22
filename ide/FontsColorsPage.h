#pragma once

#include "FontsColorsModel.h"

#include <newui/controls.h>
#include <newui/segmentedcontrol.h>
#include <newui/subview.h>
#include <newui/textfolding.h>

#include <string>
#include <vector>

namespace codetools
{
    // Options > Text Editor > Fonts and Colors (Resources/fontscolors.newui): pick a language and theme, then each
    // token kind's and editor part's color (and bold / italic / underline), and the language's font, with a preview.
    // Shows a FontsColorsModel it owns; the Options dialog writes model().changes() on Apply.
    class FontsColorsPage : public newui::SubView
    {
    public:
        FontsColorsPage();

        FontsColorsModel& model() { return *model_; }

    private:
        void wire();
        void fillItems();
        void fillFonts();
        newui::SyncReturn handleChanged(newui::Model& model);
        void refresh();
        void refreshPreview();
        void editColor();
        void editHex();
        void editFontStyle();
        void editFont();
        std::string languageTitle() const;
        // The text the preview shows for the language.
        static std::wstring sampleFor(const std::string& language);

        FontsColorsModel* model_ = nullptr;   // owned
        bool filling_ = false;
        std::vector<std::string> fonts_;   // the family list's entries after "Default"

        // In this page's view tree.
        newui::SegmentedControl* languages_ = nullptr;
        newui::SegmentedControl* theme_ = nullptr;
        newui::DropDownList* family_ = nullptr;
        newui::TextField* size_ = nullptr;
        newui::Label* fontSource_ = nullptr;
        newui::Label* fontReset_ = nullptr;
        newui::TreeView* items_ = nullptr;
        newui::Label* itemTitle_ = nullptr;
        newui::SubView* swatch_ = nullptr;
        newui::TextField* hex_ = nullptr;
        newui::Button* moreColors_ = nullptr;
        newui::Label* itemSource_ = nullptr;
        newui::SubView* fontStyleRow_ = nullptr;
        newui::Toggle* bold_ = nullptr;
        newui::Toggle* italic_ = nullptr;
        newui::Toggle* underline_ = nullptr;
        newui::Label* itemReset_ = nullptr;
        newui::Label* resetLanguage_ = nullptr;
        newui::Label* count_ = nullptr;
        newui::ScrollView* previewScroll_ = nullptr;
        newui::TextFoldingControl* preview_ = nullptr;
    };
}
