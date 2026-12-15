#pragma once

#include <newui/controls.h>
#include <newui/dialogs.h>
#include <newui/layout.h>

#include <optional>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // Edits a GridLayout's rows or columns as a list: the tracks on the left, the selected one's kind
    // (Star / Fixed / Auto) and size beside it, Add / Remove / Move Up / Move Down. Chrome is
    // Resources/gridtrackseditor.newui. Works on its own copy; tracks() is the result after OK.
    class GridTracksEditorDialog : public newui::Dialog
    {
    public:
        GridTracksEditorDialog();

        // rows picks the wording ("Rows" / "Columns"). Selects the first track, if any.
        void setTracks(const std::vector<newui::GridTrack>& tracks, bool rows);
        const std::vector<newui::GridTrack>& tracks() const { return tracks_; }

        std::optional<std::size_t> selectedIndex() const { return selected_; }
        void select(std::optional<std::size_t> index);

        // Inserts an equal-share (*) track after the selection (at the end if none) and selects it.
        void addTrack();
        void removeTrack();
        void moveUp();
        void moveDown();

        // The selected track's kind; switching gives it that kind's default size (1* / 100px).
        void setKind(newui::GridTrackKind kind);
        // The selected track's size from text ("2" = 2* for Star, 40 = 40px for Fixed); false if invalid.
        bool setValueText(const std::string& text);

        void accept();
        void cancel();

        // Shown under the list: what the selected track does, or why the typed size was refused.
        const std::string& hint() const { return hint_; }

        newui::ListView* tracksList() const { return tracksList_; }
        newui::DropDownList* kindDropDown() const { return kindDropDown_; }
        newui::TextField* valueField() const { return valueField_; }
        newui::Button* removeButton() const { return removeButton_; }
        newui::Button* upButton() const { return upButton_; }
        newui::Button* downButton() const { return downButton_; }

        static constexpr float kDefaultFixedSize = 100.0f;

    private:
        void buildChrome();
        void refreshList();
        void refreshDetail();
        void refreshHint();
        void setHint(const std::string& hint);

        std::vector<newui::GridTrack> tracks_;
        std::optional<std::size_t> selected_;
        bool rows_ = true;
        bool refreshing_ = false;   // controls being set from tracks_, not by the user
        std::string hint_;

        newui::Label* tracksLabel_ = nullptr;
        newui::ListView* tracksList_ = nullptr;
        newui::StringListModel* listModel_ = nullptr;   // owned by tracksList_'s controller
        newui::DropDownList* kindDropDown_ = nullptr;
        newui::Label* valueLabel_ = nullptr;
        newui::TextField* valueField_ = nullptr;
        newui::Label* hintLabel_ = nullptr;
        newui::Button* removeButton_ = nullptr;
        newui::Button* upButton_ = nullptr;
        newui::Button* downButton_ = nullptr;
    };
}
