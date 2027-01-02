#include "OptionsDialog.h"

#include "FontsColorsPage.h"

#include <newui/bundle.h>
#include <newui/models.h>
#include <newui/utils.h>

#include <algorithm>
#include <cmath>

namespace codetools
{
    namespace
    {
        using Kind = OptionDef::Kind;
        using CodeToolsVsix::Settings;

        std::string onOff(const std::wstring& value)
        {
            return value == L"true" ? "On" : "Off";
        }

        // As high as its text needs at the width it has.
        float fitLabel(newui::Label& label, float width)
        {
            const float height = std::ceil(dynamic_cast<const newui::LabelStyle&>(label.style()).textSize(width).height);
            label.setDesiredSize(newui::Size(0.0f, height));
            return height;
        }
    }

    OptionsDialog::OptionsDialog()
    {
        setName("options");
        newui::Bundle::instance().loadDialog(*this);
        search_ = rootView().findView<newui::TextField>("optionsSearch");
        tree_ = rootView().findView<newui::TreeView>("optionsTree");
        title_ = rootView().findView<newui::Label>("optionsTitle");
        subtitle_ = rootView().findView<newui::Label>("optionsSubtitle");
        scroll_ = rootView().findView<newui::ScrollView>("optionsScroll");
        rowsView_ = rootView().findView<newui::SubView>("optionsRows");
        status_ = rootView().findView<newui::Label>("optionsStatus");
        applyButton_ = rootView().findView<newui::Button>("optionsApply");
        if (search_ == nullptr || tree_ == nullptr || title_ == nullptr || subtitle_ == nullptr || scroll_ == nullptr ||
            rowsView_ == nullptr || status_ == nullptr || applyButton_ == nullptr)
        {
            return;
        }
        scroll_->vBar()->useFluentStyle(true);
        scroll_->hBar()->useFluentStyle(true);
        if (auto* page = rootView().findView<newui::SubView>("optionsPage"))
        {
            fontsColors_ = new FontsColorsPage();
            fontsColors_->setVisible(false);
            fontsColors_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
            page->addChild(fontsColors_);
            fontsColors_->model().onChanged.add([this](newui::Model&) {
                message_.clear();
                updateStatus();
                return newui::SyncReturn::Handled;
            });
        }
        scroll_->onSizeChanged.add([this](newui::View&, const newui::Size&) {
            fitRows();
            return newui::SyncReturn::Ignored;
        });

        fillTree();
        tree_->onSelectionChanged.add([this](newui::TreeView& tree) {
            const std::optional<std::vector<std::size_t>> path = tree.selectedPath();
            if (!path)
            {
                return newui::SyncReturn::Handled;
            }
            const auto it = treeGroups_.find(*path);
            if (it != treeGroups_.end())
            {
                group_ = it->second;
                if (!search_->text().empty())
                {
                    search_->setText(u"");   // the search handler shows group_
                }
                else
                {
                    showGroup(group_);
                }
            }
            return newui::SyncReturn::Handled;
        });
        search_->model().onChanged.add([this](newui::Model&) {
            const std::string query = newui::utf16ToUtf8(search_->text());
            if (query.find_first_not_of(' ') == std::string::npos)
            {
                showGroup(group_);
                return newui::SyncReturn::Handled;
            }
            showPage(false);
            const std::vector<const OptionDef*> found = OptionsCatalog::search(query);
            title_->setText("Search results");
            subtitle_->setText(found.empty() ? "No option matches \"" + query + "\"." : std::to_string(found.size()) + " matching options");
            showRows(found, true);
            return newui::SyncReturn::Handled;
        });

        if (auto* open = rootView().findView<newui::Label>("optionsOpenFile"))
        {
            open->setHotLink(true);
            open->onLinkClicked.add([this](newui::Label&) {
                if (apply())
                {
                    openFile_ = true;
                    close(newui::DialogResult::Cancel);
                }
                return newui::SyncReturn::Handled;
            });
        }
        if (auto* ok = rootView().findView<newui::Button>("optionsOk"))
        {
            ok->onClick.add([this](newui::Control&) {
                if (apply())
                {
                    close(newui::DialogResult::Ok);
                }
                return newui::SyncReturn::Handled;
            });
        }
        if (auto* cancel = rootView().findView<newui::Button>("optionsCancel"))
        {
            cancel->onClick.add([this](newui::Control&) {
                close(newui::DialogResult::Cancel);
                return newui::SyncReturn::Handled;
            });
        }
        applyButton_->onClick.add([this](newui::Control&) {
            apply();
            return newui::SyncReturn::Handled;
        });

        tree_->setSelectedPath(std::vector<std::size_t>{0});
        showGroup(OptionsCatalog::groups().front().path);
    }

    OptionsDialog::~OptionsDialog()
    {
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void OptionsDialog::setAllowedCommands(const std::vector<AllowedCommand>& commands)
    {
        clearRows();   // they may point at the old ones
        commands_.clear();
        for (const AllowedCommand& command : commands)
        {
            CommandRow& row = commands_.emplace_back();
            row.command = command;
            row.key = "allowedCommand." + std::to_string(commands_.size() - 1);
            row.option.setting = {row.key.c_str(), ""};
            row.option.group = OptionsCatalog::kCommands;
            row.option.title = shownCommand(command.command);
            row.option.description = "In " + command.profile + "'s environment, without a shell.";
            row.option.kind = Kind::Note;
        }
        showGroup(group_);
    }

    const OptionsDialog::CommandRow* OptionsDialog::commandRowOf(const OptionDef& option) const
    {
        for (const CommandRow& row : commands_)
        {
            if (&row.option == &option)
            {
                return &row;
            }
        }
        return nullptr;
    }

    void OptionsDialog::removeCommand(const AllowedCommand& command)
    {
        onCommandRemoved(*this, command);
        std::vector<AllowedCommand> left;
        for (const CommandRow& row : commands_)
        {
            if (!(row.command == command))
            {
                left.push_back(row.command);
            }
        }
        setAllowedCommands(left);
    }

    void OptionsDialog::fillTree()
    {
        auto* model = new newui::StringTreeModel();
        for (const OptionGroup& group : OptionsCatalog::groups())
        {
            model->rows().push_back(newui::TreeRow{group.depth(), group.title});
        }
        tree_->setModel(model);   // adopted
        // Every group open: the tree is short.
        std::vector<std::size_t> at;
        const std::vector<newui::TreeRow>& rows = model->rows();
        for (std::size_t i = 0; i < rows.size(); ++i)
        {
            if (rows[i].depth < at.size())
            {
                at.resize(rows[i].depth + 1);
                ++at.back();
            }
            else
            {
                at.push_back(0);
            }
            treeGroups_[at] = OptionsCatalog::groups()[i].path;
            if (i + 1 < rows.size() && rows[i + 1].depth > rows[i].depth)
            {
                tree_->controller().setExpanded(at, true);
            }
        }
    }

    void OptionsDialog::showGroup(const std::string& path)
    {
        const OptionGroup* group = OptionsCatalog::group(path);
        if (group == nullptr)
        {
            return;
        }
        group_ = path;
        title_->setText(group->title);
        subtitle_->setText(group->description);
        std::vector<const OptionDef*> options = OptionsCatalog::inGroup(path);
        if (path == OptionsCatalog::kCommands)
        {
            for (const CommandRow& row : commands_)
            {
                options.push_back(&row.option);
            }
        }
        showRows(options, false);
        showPage(path == OptionsCatalog::kFontsAndColors);
    }

    void OptionsDialog::showPage(bool fontsAndColors)
    {
        if (fontsColors_ == nullptr)
        {
            return;
        }
        fontsColors_->setVisible(fontsAndColors);
        scroll_->setVisible(!fontsAndColors);
        if (newui::View* page = fontsColors_->parent())
        {
            page->updateLayout();
            page->redraw();
        }
    }

    void OptionsDialog::clearRows()
    {
        rows_.clear();
        const std::vector<newui::SubView*> children = rowsView_->childViews();   // copied: removeChild changes it
        for (newui::SubView* child : children)
        {
            rowsView_->removeChild(child);
            delete child;
        }
    }

    void OptionsDialog::showRows(const std::vector<const OptionDef*>& options, bool headings)
    {
        clearRows();
        std::string lastGroup;
        for (const OptionDef* option : options)
        {
            const bool heading = headings && option->group != lastGroup;
            lastGroup = option->group;
            Row row = makeRow(*option, heading);
            if (row.option != nullptr)
            {
                rows_.push_back(row);
            }
        }
        fitRows();
        updateStatus();
    }

    OptionsDialog::Row OptionsDialog::makeRow(const OptionDef& option, bool heading)
    {
        Row row;
        newui::View* loaded = newui::Bundle::instance().loadView("optionrow");
        auto* view = dynamic_cast<newui::SubView*>(loaded);
        if (view == nullptr)
        {
            if (loaded != nullptr)
            {
                loaded->destroy();
                delete loaded;
            }
            return row;
        }
        row.option = &option;
        row.heading = heading;
        row.view = view;
        if (auto* label = view->findView<newui::Label>("optionHeading"))
        {
            label->setVisible(heading);
            if (heading)
            {
                const OptionGroup* group = OptionsCatalog::group(option.group);
                std::string text = group != nullptr ? group->path : option.group;
                std::replace(text.begin(), text.end(), '/', '>');
                label->setText(text);
            }
        }
        row.texts = view->findView<newui::SubView>("optionTexts");
        row.title = view->findView<newui::Label>("optionTitle");
        row.description = view->findView<newui::Label>("optionDescription");
        row.toggle = view->findView<newui::Toggle>("optionToggle");
        const bool text = option.kind == Kind::Text;
        row.number = view->findView<newui::TextField>(text ? "optionText" : "optionNumber");
        auto* control = view->findView<newui::SubView>("optionControl");
        row.choice = view->findView<newui::DropDownList>("optionChoice");
        row.valueText = view->findView<newui::Label>("optionValueText");
        row.reset = view->findView<newui::Label>("optionReset");
        if (row.texts == nullptr || row.title == nullptr || row.description == nullptr || control == nullptr || row.toggle == nullptr || row.number == nullptr || row.choice == nullptr || row.valueText == nullptr || row.reset == nullptr)
        {
            view->destroy();
            delete view;
            return Row();
        }
        row.title->setText(option.title);
        row.description->setText(option.description);
        control->setVisible(!text);
        // Unique names, for the GUI tests: "optionToggle.editor.wordWrap".
        const std::vector<std::wstring> keyPath = OptionsCatalog::keyPath(option.setting.key);
        std::string suffix;
        for (const std::wstring& part : keyPath)
        {
            suffix += "." + newui::wideToUtf8(part);
        }
        view->setName("optionRow" + suffix);
        row.toggle->setName("optionToggle" + suffix);
        row.number->setName("optionNumber" + suffix);
        row.choice->setName("optionChoice" + suffix);
        row.valueText->setName("optionValueText" + suffix);
        row.reset->setName("optionReset" + suffix);
        row.toggle->setVisible(option.kind == Kind::Bool);
        row.number->setVisible(option.kind == Kind::Int || text);
        row.choice->setVisible(option.kind == Kind::Choice);
        const CommandRow* command = commandRowOf(option);
        row.reset->setVisible(option.kind != Kind::Note || command != nullptr);
        if (command != nullptr)
        {
            row.reset->setDesiredSize(newui::Size(kRemoveWidth, row.reset->desiredSize().height));
        }
        if (option.kind == Kind::Choice)
        {
            auto* model = new newui::StringListModel();
            for (const std::string& choice : option.choices)
            {
                model->addItem(choice);
            }
            row.choice->setModel(model);   // adopted
        }

        const OptionDef* key = &option;
        row.toggle->onCheckedChanged.add([this, key](newui::Toggle& toggle) {
            if (!filling_)
            {
                edit(*key, toggle.isChecked() ? L"true" : L"false");
            }
            return newui::SyncReturn::Handled;
        });
        newui::TextField* number = row.number;
        number->model().onChanged.add([this, key, number](newui::Model&) {
            if (!filling_)
            {
                edit(*key, newui::toWideString(number->text()));
            }
            return newui::SyncReturn::Handled;
        });
        row.choice->onSelectionChanged.add([this, key](newui::DropDownList& list) {
            if (!filling_ && list.selectedIndex() && *list.selectedIndex() < key->choices.size())
            {
                edit(*key, newui::utf8ToWide(key->choices[*list.selectedIndex()]));
            }
            return newui::SyncReturn::Handled;
        });
        row.reset->onLinkClicked.add([this, key](newui::Label&) {
            if (const CommandRow* clicked = commandRowOf(*key))
            {
                // After this click, as it frees the row. Idle work: a dialog's loop does not run post()s.
                newui::RunLoop::current().postIdle(this, [this, command = clicked->command]() {
                    removeCommand(command);
                    return true;   // once
                });
                return newui::SyncReturn::Handled;
            }
            edit(*key, newui::utf8ToWide(key->setting.defaultValue));
            return newui::SyncReturn::Handled;
        });

        rowsView_->addChild(view);
        fillRow(row);
        return row;
    }

    void OptionsDialog::fillRow(Row& row)
    {
        const OptionDef& option = *row.option;
        const std::wstring value = valueOf(option);
        filling_ = true;
        switch (option.kind)
        {
        case Kind::Bool:
            row.toggle->setChecked(value == L"true");
            row.valueText->setText(onOff(value));
            break;
        case Kind::Int:
        case Kind::Text:
            if (newui::toWideString(row.number->text()) != value)
            {
                row.number->setText(newui::fromWide(value));
            }
            row.valueText->setText(option.unit);
            break;
        case Kind::Choice:
        {
            const auto it = std::find(option.choices.begin(), option.choices.end(), newui::wideToUtf8(value));
            row.choice->setSelectedIndex(it == option.choices.end() ? std::nullopt
                                                                    : std::optional<std::size_t>(it - option.choices.begin()));
            row.valueText->setText("");
            break;
        }
        case Kind::Note:
            row.valueText->setText(option.note);
            break;
        }
        filling_ = false;
        const bool changed = option.kind != Kind::Note && value != newui::utf8ToWide(option.setting.defaultValue);
        const bool command = commandRowOf(option) != nullptr;
        row.reset->setText(command ? "Remove" : changed ? "Reset" : "");
        row.reset->setHotLink(command || changed);
    }

    void OptionsDialog::fitRows()
    {
        if (scroll_ == nullptr || rowsView_ == nullptr)
        {
            return;
        }
        fitSubtitle();   // may leave less room for the rows
        const newui::Rect client = scroll_->getClientBounds();
        const auto fit = [this](float width) {
            rowsView_->setBounds(newui::Rect(0.0f, 0.0f, width, rowsView_->bounds().height()));
            rowsView_->updateLayout();   // gives the texts their widths
            float height = 0.0f;
            for (const Row& row : rows_)
            {
                height += fitRow(row);
            }
            return height;
        };
        float width = client.width();
        float height = fit(width);
        if (height > client.height())
        {
            width = std::max(0.0f, width - kBarWidth);
            height = fit(width);
        }
        scroll_->setContentSize(newui::Size(width, height));   // first: it gives the rows the visible part's size
        rowsView_->setBounds(newui::Rect(0.0f, 0.0f, width, std::max(height, client.height())));
        rowsView_->updateLayout();
    }

    void OptionsDialog::fitSubtitle()
    {
        newui::View* page = subtitle_->parent();
        const float width = subtitle_->bounds().width();
        if (page == nullptr || width <= 0.0f)
        {
            return;   // not laid out yet
        }
        const float before = subtitle_->desiredSize().height;
        const float height = fitLabel(*subtitle_, width) + kSubtitleGap;
        subtitle_->setDesiredSize(newui::Size(0.0f, height));
        if (height != before)
        {
            page->updateLayout();
        }
    }

    float OptionsDialog::fitRow(const Row& row)
    {
        const float width = row.texts->bounds().width();
        float texts = fitLabel(*row.title, width) + fitLabel(*row.description, width);
        if (row.option->kind == Kind::Text)
        {
            row.description->setDesiredSize(newui::Size(0.0f, row.description->desiredSize().height + kFieldGap));
            texts += kFieldGap + kFieldHeight;
        }
        row.texts->setDesiredSize(newui::Size(0.0f, texts));
        const float line = std::max(kMinRowHeight, texts + 2.0f * kRowPadding + kRowGap);
        const float height = line + (row.heading ? kHeadingHeight : 0.0f);
        row.view->setDesiredSize(newui::Size(0.0f, height));
        return height;
    }

    std::wstring OptionsDialog::savedValueOf(const OptionDef& option) const
    {
        const Settings& settings = Settings::instance();
        switch (option.kind)
        {
        case Kind::Bool:
            return settings.getBool(option.setting) ? L"true" : L"false";
        case Kind::Int:
            return std::to_wstring(settings.getInt(option.setting, option.minValue, option.maxValue));
        case Kind::Choice:
        case Kind::Text:
            return settings.getString(option.setting);
        default:
            return std::wstring();
        }
    }

    std::wstring OptionsDialog::valueOf(const OptionDef& option) const
    {
        const auto it = edits_.find(&option);
        return it != edits_.end() ? it->second : savedValueOf(option);
    }

    void OptionsDialog::edit(const OptionDef& option, const std::wstring& value)
    {
        edits_[&option] = value;
        message_.clear();
        for (Row& row : rows_)
        {
            if (row.option == &option)
            {
                fillRow(row);
            }
        }
        updateStatus();
    }

    std::vector<OptionChange> OptionsDialog::changes() const
    {
        std::vector<OptionChange> out;
        for (const auto& [option, value] : edits_)
        {
            if (value != savedValueOf(*option))
            {
                out.emplace_back(option, value);
            }
        }
        return out;
    }

    void OptionsDialog::updateStatus()
    {
        const std::vector<OptionChange> pending = changes();
        const std::size_t looks = fontsColors_ != nullptr ? fontsColors_->model().changes().size() : 0;
        for (const OptionChange& change : pending)
        {
            const std::string problem = OptionsCatalog::check(*change.first, change.second);
            if (!problem.empty())
            {
                status_->setText(change.first->title + " " + problem);
                applyButton_->setEnabled(false);
                return;
            }
        }
        const std::size_t count = pending.size() + looks;
        applyButton_->setEnabled(count > 0);
        if (count > 0)
        {
            status_->setText(std::to_string(count) + (count == 1 ? " change" : " changes") + " not applied");
        }
        else
        {
            status_->setText(message_.empty() ? "Only values that differ from the default are written." : message_);
        }
    }

    bool OptionsDialog::apply()
    {
        const std::vector<OptionChange> pending = changes();
        const std::vector<KeyChange> looks = fontsColors_ != nullptr ? fontsColors_->model().changes() : std::vector<KeyChange>();
        if (pending.empty() && looks.empty())
        {
            return true;
        }
        const std::string problem = OptionsCatalog::writeChanges(path_, pending, looks);
        if (!problem.empty())
        {
            message_.clear();
            status_->setText(problem);
            return false;
        }
        if (onApplied)
        {
            onApplied();   // Settings now hold the new values
        }
        edits_.clear();
        if (fontsColors_ != nullptr)
        {
            fontsColors_->model().markSaved();
        }
        message_ = "Saved. Comments and layout in the file are kept.";
        for (Row& row : rows_)
        {
            fillRow(row);
        }
        updateStatus();
        return true;
    }
}
