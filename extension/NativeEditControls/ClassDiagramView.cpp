#include "ClassDiagramView.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/layout.h>
#include <newui/runloop.h>
#include <newui/utils.h>

namespace CodeToolsVsix
{
    ClassDiagramView* ClassDiagramView::create(newui::View& host)
    {
        auto hostLayout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
        hostLayout->setSpacing(0.0f);
        hostLayout->setPadding(0.0f);
        host.setLayout(std::move(hostLayout));
        auto* view = new ClassDiagramView();
        host.addChild(view);
        if (!view->setup()) {
            view->free();
            return nullptr;
        }
        return view;
    }

    bool ClassDiagramView::setup()
    {
        setName("classDiagramView");
        setVisible(true);
        setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        auto layout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
        layout->setSpacing(0.0f);
        layout->setPadding(0.0f);
        setLayout(std::move(layout));

        newui::View* loaded = newui::Bundle::instance().loadView("classdiagram");
        auto* content = dynamic_cast<newui::SubView*>(loaded);
        if (content == nullptr) {
            if (loaded != nullptr) {
                loaded->free();
            }
            return false;
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        newui::View* host = content->findView("canvasHost");
        count_ = dynamic_cast<newui::Label*>(content->findView("diagramCount"));
        note_ = dynamic_cast<newui::Label*>(content->findView("diagramNote"));
        if (host == nullptr || count_ == nullptr || note_ == nullptr) {
            return false;
        }
        canvas_ = new ClassDiagramCanvas();
        host->addChild(canvas_);
        canvas_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        if (auto* addClass = dynamic_cast<newui::Control*>(content->findView("addClassButton"))) {
            connect(addClass->onClick, [this](newui::Control&) {
                newui::RunLoop::current().post(this, [this]() { canvas_->beginAddClass(); });   // after the click
                return newui::SyncReturn::Handled;
            });
        }

        connect(model().onChanged, [this](newui::Model& sender) { return handleModelChanged(sender); });
        connect(model().onViewChanged, [this](ClassDiagramModel&) {
            if (!path_.empty()) {
                onViewChanged(*this);
            }
            return newui::SyncReturn::Handled;
        });
        connect(canvas_->onOpenLocation, [this](ClassDiagramCanvas&, const std::string& file, std::size_t line, bool activate) {
            onOpenLocation(*this, file, line, activate);
            return newui::SyncReturn::Handled;
        });
        connect(canvas_->onUndoWanted, [this](ClassDiagramCanvas&) {
            onUndoWanted(*this);
            return newui::SyncReturn::Handled;
        });
        connect(canvas_->onMemberEdit, [this](ClassDiagramCanvas&, const MemberEditRequest& request) {
            onMemberEdit(*this, request);
            return newui::SyncReturn::Handled;
        });
        connect(canvas_->onMemberEditNow, [this](ClassDiagramCanvas&, const MemberEditRequest& request, std::string& error) {
            if (onMemberEditNow.empty()) {
                return newui::SyncReturn::Ignored;
            }
            onMemberEditNow.syncCallFirst(*this, request, error);
            return newui::SyncReturn::Handled;
        });
        connect(canvas_->onBackendWanted, [this](ClassDiagramCanvas&, const std::string& language, const ClassEditBackend*& backend) {
            onBackendWanted.syncCallFirst(*this, language, backend);
            return newui::SyncReturn::Handled;
        });
        connect(canvas_->onMemberTextWanted, [this](ClassDiagramCanvas&, const std::string& classId, const std::string& memberId,
                                                    MemberText what, std::string& text) {
            onMemberTextWanted.syncCallFirst(*this, classId, memberId, what, text);
            return newui::SyncReturn::Handled;
        });
        connect(canvas_->onFindByName, [this](ClassDiagramCanvas&, const std::string& id) {
            // The dialog runs its own loop: not from inside the click that asked for it.
            newui::RunLoop::current().post(this, [this, id]() { findByName(id); });
            return newui::SyncReturn::Handled;
        });
        refreshStatus();
        return true;
    }

    void ClassDiagramView::beforeDestruction()
    {
        if (newui::RunLoop::current()) {
            newui::RunLoop::current().cancelPosts(this);
        }
        if (source_ != nullptr) {
            source_->removeUser();
            source_ = nullptr;
        }
        newui::SubView::beforeDestruction();
    }

    void ClassDiagramView::setSource(ClassViewModel* source)
    {
        if (source_ != nullptr || source == nullptr) {
            throw std::runtime_error("ClassDiagramView::setSource: set once, to a model");
        }
        source_ = source;
        connect(source->onFreeing(), [this](newui::Component&) {
            source_ = nullptr;
            return newui::SyncReturn::Handled;
        });
        connect(source->onTypesChanged, [this](ClassViewModel& sender, const std::vector<std::string>&) {
            model().setSnapshot(sender.snapshot());
            return newui::SyncReturn::Handled;
        });
        connect(source->onChanged, [this](newui::Model&) {
            canvas_->setFollowsCaret(source_->followsCaret());
            return newui::SyncReturn::Handled;
        });
        canvas_->setFollowsCaret(source->followsCaret());
        model().setSnapshot(source->snapshot());
        source->addUser();
    }

    bool ClassDiagramView::load(const std::wstring& path, std::string& error)
    {
        if (!model().load(newui::wideToUtf8(path), error)) {
            return false;
        }
        path_ = path;
        isNew_ = false;
        // This user's view of it; else one an older file still carries (not written back: the next save drops it).
        classmodel::DiagramView view;
        bool found = false;
        onViewWanted.syncCallFirst(*this, view, found);
        if (found && view.zoom > 0.0) {
            model().setView(view);
        } else if (model().document().hasView) {
            model().setView(model().document().view);
        }
        canvas_->repaint();
        return true;
    }

    bool ClassDiagramView::loadNew(const std::wstring& path, const std::string& text, std::string& error)
    {
        path_ = path;
        if (!model().loadText(text, error)) {
            path_.clear();
            return false;
        }
        isNew_ = true;
        return true;
    }

    bool ClassDiagramView::save(const std::wstring& path, std::string& error)
    {
        if (!model().save(newui::wideToUtf8(path), error)) {
            return false;
        }
        const bool moved = path != path_;
        path_ = path;
        isNew_ = false;
        if (moved) {
            onViewChanged(*this);   // kept under its new name
        }
        onStateChanged(*this);
        return true;
    }

    newui::SyncReturn ClassDiagramView::handleModelChanged(newui::Model&)
    {
        refreshStatus();
        if (model().isDirty() != wasDirty_) {
            wasDirty_ = model().isDirty();
            onStateChanged(*this);
        }
        return newui::SyncReturn::Handled;
    }

    void ClassDiagramView::refreshStatus()
    {
        const ClassDiagramModel& m = model();
        std::size_t missing = 0;
        for (const ClassDiagramModel::Box& box : m.boxes()) {
            missing += box.state == ClassDiagramModel::State::Missing ? 1 : 0;
        }
        const std::size_t classes = m.boxes().size();
        const std::size_t relations = m.edges().size();
        count_->setText(std::to_string(classes) + (classes == 1 ? " class, " : " classes, ") + std::to_string(relations) +
                        (relations == 1 ? " relationship" : " relationships"));
        std::string note;
        if (!m.ready() && classes > 0) {
            note = "Reading the project...";
        } else if (missing > 0 && m.ready()) {
            note = std::to_string(missing) + (missing == 1 ? " class wasn't found" : " classes weren't found") +
                   ": right-click a greyed box to remove it or find it by name.";
        } else if (m.elementCount() > ClassDiagramModel::kSplitAbove) {
            note = "This diagram is getting large: consider splitting it (Show in New Diagram on a class in the Symbols view).";
        }
        note_->setText(note);
    }

    void ClassDiagramView::findByName(const std::string& id)
    {
        const ClassDiagramModel::Box* box = model().box(id);
        if (box == nullptr) {
            return;
        }
        FindClassDialog dialog(model().snapshot(), box->name);
        if (dialog.showModal(static_cast<newui::View*>(this)) == newui::DialogResult::Ok && !dialog.chosenId().empty()) {
            model().repoint(id, dialog.chosenId());
            canvas_->select(dialog.chosenId());
        }
    }

    // --- FindClassDialog ----------------------------------------------------------------------------------------------

    FindClassDialog::FindClassDialog(const ClassSnapshot& snapshot, const std::string& missingName) : snapshot_(snapshot)
    {
        setName("findclass");
        newui::Bundle::instance().loadDialog(*this);
        name_ = rootView().findView<newui::TextField>("nameInput");
        list_ = rootView().findView<newui::ListView>("classList");
        use_ = rootView().findView<newui::Button>("useButton");
        auto* label = rootView().findView<newui::Label>("missingLabel");
        auto* cancel = rootView().findView<newui::Button>("cancelButton");
        if (name_ == nullptr || list_ == nullptr || use_ == nullptr || label == nullptr || cancel == nullptr) {
            throw std::runtime_error("FindClassDialog: findclass.newui is missing a view");
        }
        label->setText("\"" + missingName + "\" wasn't found. Pick the class this box stands for:");
        list_->setModel(new newui::StringListModel());
        // The last part of the old name is what most renames keep or change a little.
        const std::size_t colon = missingName.rfind("::");
        name_->setText(newui::utf8ToUtf16(colon == std::string::npos ? missingName : missingName.substr(colon + 2)));
        name_->model().onChanged.add([this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Handled;
        });
        name_->onReturnPressed.add([this](newui::TextField&) {
            accept();
            return newui::SyncReturn::Handled;
        });
        list_->onSelectionChanged.add([this](newui::ListView&) {
            use_->setEnabled(list_->selectedIndex().has_value());
            return newui::SyncReturn::Handled;
        });
        use_->onClick.add([this](newui::Control&) {
            accept();
            return newui::SyncReturn::Handled;
        });
        cancel->onClick.add([this](newui::Control&) {
            close(newui::DialogResult::Cancel);
            return newui::SyncReturn::Handled;
        });
        refresh();
    }

    void FindClassDialog::refresh()
    {
        const std::string filter = newui::toLowerCase(newui::utf16ToUtf8(name_->text()));
        auto* model = dynamic_cast<newui::StringListModel*>(list_->model());
        list_->clearSelection();
        model->clear();
        ids_.clear();
        for (const auto& entry : snapshot_.types) {
            const std::string& name = entry.second->qualifiedName;
            if (!filter.empty() && newui::toLowerCase(name).find(filter) == std::string::npos) {
                continue;
            }
            ids_.push_back(entry.first);
            model->addItem(name);
            if (ids_.size() >= kMaxListed) {
                break;
            }
        }
        if (ids_.size() == 1) {
            list_->setSelectedIndex(0);
        }
        use_->setEnabled(list_->selectedIndex().has_value());
    }

    void FindClassDialog::accept()
    {
        const std::optional<std::size_t> row = list_->selectedIndex();
        if (!row.has_value() || *row >= ids_.size()) {
            return;
        }
        chosenId_ = ids_[*row];
        close(newui::DialogResult::Ok);
    }
}
