#include "../extension/NativeEditControls/GridTracksEditorDialog.h"
#include "../extension/NativeEditControls/TextEncoding.h"

#include <gtest/gtest.h>
#include <newui/utils.h>

using CodeToolsVsix::GridTracksEditorDialog;
using newui::GridTrack;
using newui::GridTrackKind;

// The dialog's logic (not showModal): the list editor behind the rows / columns "..." button.

TEST(GridTracksEditorDialog, ItsChromeComesFromTheNewuiResource)
{
    GridTracksEditorDialog dialog;
    EXPECT_NE(dialog.tracksList(), nullptr);
    EXPECT_NE(dialog.kindDropDown(), nullptr);
    EXPECT_NE(dialog.valueField(), nullptr);
    EXPECT_NE(dialog.removeButton(), nullptr);
}

TEST(GridTracksEditorDialog, ShowsOneListRowPerTrackAndTheSelectedTracksKindAndSize)
{
    GridTracksEditorDialog dialog;
    dialog.setTracks({ { GridTrackKind::Fixed, 40.0f }, { GridTrackKind::Star, 2.0f } }, true);
    ASSERT_NE(dialog.tracksList()->model(), nullptr);
    EXPECT_EQ(dialog.tracksList()->model()->size(), 2u);
    EXPECT_EQ(dialog.selectedIndex(), std::optional<std::size_t>(0));
    EXPECT_EQ(dialog.kindDropDown()->selectedIndex(), std::optional<std::size_t>(1));   // Fixed
    EXPECT_EQ(newui::utf16ToUtf8(dialog.valueField()->text()), "40");
    EXPECT_FALSE(dialog.upButton()->isEnabled());
    EXPECT_TRUE(dialog.downButton()->isEnabled());

    dialog.select(1);
    EXPECT_EQ(dialog.kindDropDown()->selectedIndex(), std::optional<std::size_t>(0));   // Star
    EXPECT_EQ(newui::utf16ToUtf8(dialog.valueField()->text()), "2");
}

TEST(GridTracksEditorDialog, AddRemoveAndMoveEditTheList)
{
    GridTracksEditorDialog dialog;
    dialog.setTracks({}, false);
    EXPECT_FALSE(dialog.removeButton()->isEnabled());
    EXPECT_NE(dialog.hint().find("one cell"), std::string::npos) << dialog.hint();

    dialog.addTrack();
    dialog.addTrack();
    ASSERT_EQ(dialog.tracks().size(), 2u);
    EXPECT_EQ(dialog.selectedIndex(), std::optional<std::size_t>(1));
    dialog.setKind(GridTrackKind::Auto);

    dialog.moveUp();
    EXPECT_EQ(dialog.tracks()[0].kind, GridTrackKind::Auto);
    EXPECT_EQ(dialog.selectedIndex(), std::optional<std::size_t>(0));
    dialog.moveDown();
    EXPECT_EQ(dialog.tracks()[1].kind, GridTrackKind::Auto);

    dialog.removeTrack();
    ASSERT_EQ(dialog.tracks().size(), 1u);
    EXPECT_EQ(dialog.tracks()[0].kind, GridTrackKind::Star);
    EXPECT_EQ(dialog.selectedIndex(), std::optional<std::size_t>(0));
}

TEST(GridTracksEditorDialog, KindAndSizeEditTheSelectedTrack)
{
    GridTracksEditorDialog dialog;
    dialog.setTracks({ {} }, true);

    dialog.setKind(GridTrackKind::Fixed);
    EXPECT_FLOAT_EQ(dialog.tracks()[0].value, GridTracksEditorDialog::kDefaultFixedSize);
    EXPECT_TRUE(dialog.setValueText("48"));
    EXPECT_FLOAT_EQ(dialog.tracks()[0].value, 48.0f);
    EXPECT_FALSE(dialog.setValueText("4x"));
    EXPECT_FLOAT_EQ(dialog.tracks()[0].value, 48.0f);
    EXPECT_EQ(dialog.hint().rfind("! ", 0), 0u) << dialog.hint();

    // Typing into the field edits the track (the field's own change notification).
    dialog.valueField()->setText(u"64");
    EXPECT_FLOAT_EQ(dialog.tracks()[0].value, 64.0f);

    dialog.setKind(GridTrackKind::Auto);
    EXPECT_FALSE(dialog.valueField()->isEnabled());
    EXPECT_FALSE(dialog.setValueText("10"));

    dialog.setKind(GridTrackKind::Star);
    EXPECT_FALSE(dialog.setValueText("0"));   // a zero share makes no sense
    EXPECT_TRUE(dialog.setValueText("1.5"));
    EXPECT_FLOAT_EQ(dialog.tracks()[0].value, 1.5f);
}
