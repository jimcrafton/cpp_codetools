#include "GridTracksEditorDialog.h"

#include "PropertyEditor.h"
#include "TextEncoding.h"

#include <newui/bundle.h>
#include <newui/utils.h>

#include <algorithm>
#include <utility>

namespace CodeToolsVsix
{
    namespace
    {
        // Dropdown order.
        const newui::GridTrackKind kKinds[] = { newui::GridTrackKind::Star, newui::GridTrackKind::Fixed, newui::GridTrackKind::Auto };

        std::size_t kindIndex(newui::GridTrackKind kind)
        {
            for (std::size_t i = 0; i < 3; ++i) {
                if (kKinds[i] == kind) {
                    return i;
                }
            }
            return 0;
        }

        std::string valueText(const newui::GridTrack& track)
        {
            if (track.kind == newui::GridTrackKind::Auto) {
                return std::string();
            }
            std::string text = GridTracksPropertyEditor::format({ newui::GridTrack{ newui::GridTrackKind::Fixed, track.value } });
            return text.substr(0, text.size() - 2);   // drop "px": the label says what the number is
        }
    }

    GridTracksEditorDialog::GridTracksEditorDialog()
    {
        setName("gridtrackseditor");
        newui::Bundle::instance().loadDialog(*this);
        buildChrome();
    }

    void GridTracksEditorDialog::buildChrome()
    {
        newui::View& root = rootView();
        tracksLabel_ = root.findView<newui::Label>("tracksLabel");
        tracksList_ = root.findView<newui::ListView>("tracksList");
        kindDropDown_ = root.findView<newui::DropDownList>("kindDropDown");
        valueLabel_ = root.findView<newui::Label>("valueLabel");
        valueField_ = root.findView<newui::TextField>("valueInput");
        hintLabel_ = root.findView<newui::Label>("hintLabel");
        removeButton_ = root.findView<newui::Button>("removeButton");
        upButton_ = root.findView<newui::Button>("upButton");
        downButton_ = root.findView<newui::Button>("downButton");

        if (tracksList_ != nullptr) {
            listModel_ = new newui::StringListModel();
            tracksList_->setModel(listModel_);
            tracksList_->onSelectionChanged.add([this](newui::ListView& list) {
                if (!refreshing_) {
                    select(list.selectedIndex());
                }
                return newui::SyncReturn::Handled;
            });
        }
        if (kindDropDown_ != nullptr) {
            auto* kinds = new newui::StringListModel();
            kinds->items() = { "Star (share of the rest)", "Fixed (pixels)", "Auto (fits its content)" };
            kindDropDown_->setModel(kinds);
            kindDropDown_->onSelectionChanged.add([this](newui::DropDownList& dropdown) {
                if (!refreshing_ && dropdown.selectedIndex().has_value() && *dropdown.selectedIndex() < 3) {
                    setKind(kKinds[*dropdown.selectedIndex()]);
                }
                return newui::SyncReturn::Handled;
            });
        }
        if (valueField_ != nullptr) {
            valueField_->model().onChanged.add([this](newui::Model&) {
                if (!refreshing_) {
                    setValueText(newui::utf16ToUtf8(valueField_->text()));
                }
                return newui::SyncReturn::Handled;
            });
            valueField_->onReturnPressed.add([this](newui::TextField&) {
                accept();
                return newui::SyncReturn::Handled;
            });
        }

        auto onClick = [this](const char* name, void (GridTracksEditorDialog::*action)()) {
            if (auto* button = rootView().findView<newui::Button>(name)) {
                button->onClick.add([this, action](newui::Control&) {
                    (this->*action)();
                    return newui::SyncReturn::Handled;
                });
            }
        };
        onClick("addButton", &GridTracksEditorDialog::addTrack);
        onClick("removeButton", &GridTracksEditorDialog::removeTrack);
        onClick("upButton", &GridTracksEditorDialog::moveUp);
        onClick("downButton", &GridTracksEditorDialog::moveDown);
        onClick("okButton", &GridTracksEditorDialog::accept);
        onClick("cancelButton", &GridTracksEditorDialog::cancel);
    }

    void GridTracksEditorDialog::setTracks(const std::vector<newui::GridTrack>& tracks, bool rows)
    {
        tracks_ = tracks;
        rows_ = rows;
        setTitle(rows ? "Rows" : "Columns");
        if (tracksLabel_ != nullptr) {
            tracksLabel_->setText(rows ? "Rows, top to bottom" : "Columns, left to right");
        }
        selected_ = tracks_.empty() ? std::nullopt : std::optional<std::size_t>(0);
        refreshList();
        refreshDetail();
    }

    void GridTracksEditorDialog::select(std::optional<std::size_t> index)
    {
        selected_ = index.has_value() && *index < tracks_.size() ? index : std::nullopt;
        refreshList();
        refreshDetail();
    }

    void GridTracksEditorDialog::addTrack()
    {
        const std::size_t at = selected_.has_value() ? *selected_ + 1 : tracks_.size();
        tracks_.insert(tracks_.begin() + static_cast<std::ptrdiff_t>(at), newui::GridTrack{ newui::GridTrackKind::Star, 1.0f });
        select(at);
    }

    void GridTracksEditorDialog::removeTrack()
    {
        if (!selected_.has_value()) {
            return;
        }
        tracks_.erase(tracks_.begin() + static_cast<std::ptrdiff_t>(*selected_));
        if (tracks_.empty()) {
            select(std::nullopt);
        } else {
            select(std::min(*selected_, tracks_.size() - 1));
        }
    }

    void GridTracksEditorDialog::moveUp()
    {
        if (!selected_.has_value() || *selected_ == 0) {
            return;
        }
        std::swap(tracks_[*selected_], tracks_[*selected_ - 1]);
        select(*selected_ - 1);
    }

    void GridTracksEditorDialog::moveDown()
    {
        if (!selected_.has_value() || *selected_ + 1 >= tracks_.size()) {
            return;
        }
        std::swap(tracks_[*selected_], tracks_[*selected_ + 1]);
        select(*selected_ + 1);
    }

    void GridTracksEditorDialog::setKind(newui::GridTrackKind kind)
    {
        if (!selected_.has_value() || tracks_[*selected_].kind == kind) {
            return;
        }
        newui::GridTrack& track = tracks_[*selected_];
        track.kind = kind;
        track.value = kind == newui::GridTrackKind::Fixed ? kDefaultFixedSize
            : kind == newui::GridTrackKind::Star ? 1.0f : 0.0f;
        refreshList();
        refreshDetail();
    }

    bool GridTracksEditorDialog::setValueText(const std::string& text)
    {
        if (!selected_.has_value() || tracks_[*selected_].kind == newui::GridTrackKind::Auto) {
            return false;
        }
        newui::GridTrack& track = tracks_[*selected_];
        const bool star = track.kind == newui::GridTrackKind::Star;
        float value = 0.0f;
        bool ok = false;
        try {
            std::size_t consumed = 0;
            value = std::stof(text, &consumed);
            ok = text.find_first_not_of(" ", consumed) == std::string::npos && value >= 0.0f && !(star && value == 0.0f);
        } catch (const std::exception&) {
        }
        if (!ok) {
            setHint(star ? "! A share must be a number above 0" : "! A size must be a number of pixels, 0 or more");
            return false;
        }
        track.value = value;
        refreshList();
        refreshHint();   // not refreshDetail(): that would reformat the text being typed
        return true;
    }

    void GridTracksEditorDialog::accept()
    {
        close(newui::DialogResult::Ok);
    }

    void GridTracksEditorDialog::cancel()
    {
        close(newui::DialogResult::Cancel);
    }

    void GridTracksEditorDialog::refreshList()
    {
        if (listModel_ == nullptr) {
            return;
        }
        const bool was = refreshing_;
        refreshing_ = true;
        std::vector<std::string> items;
        for (std::size_t i = 0; i < tracks_.size(); ++i) {
            items.push_back(std::to_string(i + 1) + ".  " + GridTracksPropertyEditor::format({ tracks_[i] }));
        }
        listModel_->items() = std::move(items);
        listModel_->onChanged(*listModel_);
        tracksList_->setSelectedIndex(selected_);
        refreshing_ = was;
    }

    void GridTracksEditorDialog::refreshDetail()
    {
        const bool was = refreshing_;
        refreshing_ = true;
        const newui::GridTrack* track = selected_.has_value() ? &tracks_[*selected_] : nullptr;
        if (kindDropDown_ != nullptr) {
            kindDropDown_->setEnabled(track != nullptr);
            kindDropDown_->setSelectedIndex(track != nullptr ? std::optional<std::size_t>(kindIndex(track->kind)) : std::nullopt);
        }
        const bool hasValue = track != nullptr && track->kind != newui::GridTrackKind::Auto;
        if (valueLabel_ != nullptr) {
            valueLabel_->setText(track != nullptr && track->kind == newui::GridTrackKind::Star ? "Share" : "Size (pixels)");
        }
        if (valueField_ != nullptr) {
            valueField_->setEnabled(hasValue);
            const std::wstring text = hasValue ? utf8ToWide(valueText(*track)) : std::wstring();
            if (newui::toWideString(valueField_->text()) != text) {
                valueField_->setText(newui::fromWide(text));
            }
        }
        if (removeButton_ != nullptr) removeButton_->setEnabled(track != nullptr);
        if (upButton_ != nullptr) upButton_->setEnabled(track != nullptr && *selected_ > 0);
        if (downButton_ != nullptr) downButton_->setEnabled(track != nullptr && *selected_ + 1 < tracks_.size());
        refreshHint();
        refreshing_ = was;
    }

    void GridTracksEditorDialog::refreshHint()
    {
        const newui::GridTrack* track = selected_.has_value() ? &tracks_[*selected_] : nullptr;
        const char* noun = rows_ ? "row" : "column";
        if (tracks_.empty()) {
            setHint(std::string("No ") + noun + "s: the grid is one cell. Add one to split it.");
        } else if (track == nullptr) {
            setHint(std::string());
        } else if (track->kind == newui::GridTrackKind::Star) {
            setHint(std::string("Shares the space the other ") + noun + "s leave, in proportion to its share.");
        } else if (track->kind == newui::GridTrackKind::Fixed) {
            setHint(std::string("Always this many pixels."));
        } else {
            setHint(std::string("As big as the largest control placed in it."));
        }
    }

    void GridTracksEditorDialog::setHint(const std::string& hint)
    {
        hint_ = hint;
        if (hintLabel_ != nullptr) {
            hintLabel_->setText(hint);
        }
    }
}
