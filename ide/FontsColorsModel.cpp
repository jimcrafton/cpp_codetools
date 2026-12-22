#include "FontsColorsModel.h"

namespace codetools
{
    void FontsColorsModel::load(const Appearance& saved)
    {
        saved_ = saved;
        edited_ = saved;
        onChanged(*this);
    }

    void FontsColorsModel::setLanguage(const std::string& language)
    {
        if (language != language_)
        {
            language_ = language;
            onChanged(*this);
        }
    }

    void FontsColorsModel::setDark(bool dark)
    {
        if (dark != dark_)
        {
            dark_ = dark;
            onChanged(*this);
        }
    }

    void FontsColorsModel::setItem(Appearance::Item item)
    {
        if (item != item_)
        {
            item_ = item;
            onChanged(*this);
        }
    }

    std::optional<FontsColorsModel::Appearance::Look> FontsColorsModel::ownLook() const
    {
        return edited_.own(language_, dark_, item_);
    }

    FontsColorsModel::Appearance::Look FontsColorsModel::look(Appearance::Source* from) const
    {
        return edited_.resolve(language_, dark_, item_, from);
    }

    void FontsColorsModel::setLook(std::optional<Appearance::Look> look)
    {
        if (look && !Appearance::info(item_).fontStyle)
        {
            look->bold = look->italic = look->underline = false;
        }
        if (look == ownLook())
        {
            return;
        }
        edited_.set(language_, dark_, item_, look);
        onChanged(*this);
    }

    void FontsColorsModel::setFont(const Appearance::Font& font)
    {
        if (font != edited_.ownFont(language_))
        {
            edited_.setFont(language_, font);
            onChanged(*this);
        }
    }

    void FontsColorsModel::resetLanguage()
    {
        edited_.clear(language_, dark_);
        edited_.setFont(language_, Appearance::Font());
        onChanged(*this);
    }

    std::vector<KeyChange> FontsColorsModel::changes() const
    {
        return edited_.changesFrom(saved_);
    }

    void FontsColorsModel::markSaved()
    {
        saved_ = edited_;
        onChanged(*this);
    }
}
