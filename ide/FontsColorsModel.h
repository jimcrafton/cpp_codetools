#pragma once

#include "OptionsCatalog.h"

#include <EditorAppearance.h>

#include <newui/models.h>

#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // What the Fonts and Colors page shows: the appearance being edited (against the one saved), and which language,
    // theme and item it is on. Fires onChanged on every change.
    class FontsColorsModel : public newui::Model
    {
    public:
        using Appearance = CodeToolsVsix::EditorAppearance;

        // Starts editing `saved` afresh.
        void load(const Appearance& saved);
        const Appearance& edited() const { return edited_; }

        const std::string& language() const { return language_; }
        void setLanguage(const std::string& language);
        bool dark() const { return dark_; }
        void setDark(bool dark);
        Appearance::Item item() const { return item_; }
        void setItem(Appearance::Item item);

        // The current item's look as the language sets it (nullopt: inherited), and as it resolves.
        std::optional<Appearance::Look> ownLook() const;
        Appearance::Look look(Appearance::Source* from = nullptr) const;
        // Sets (or, with nullopt, stops setting) the current item for the language and theme.
        void setLook(std::optional<Appearance::Look> look);
        void setFont(const Appearance::Font& font);
        // Drops what the language sets for the theme, and its font.
        void resetLanguage();

        // What to write to the settings file; empty when nothing changed.
        std::vector<KeyChange> changes() const;
        // The changes were written: they are the saved state now.
        void markSaved();

        bool empty() const override { return false; }

    private:
        Appearance saved_;
        Appearance edited_;
        std::string language_ = Appearance::kAll;
        bool dark_ = true;
        Appearance::Item item_ = Appearance::Item::Keyword;
    };
}
