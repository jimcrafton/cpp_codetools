#include "ReferencesController.h"

#include "CommandsController.h"
#include "DocumentsController.h"
#include "LanguageController.h"
#include "OutputController.h"
#include "ReferencesModel.h"
#include "ReferencesPanel.h"

#include <ClassEdits.h>
#include <InlineEditField.h>

#include <newui/controls.h>
#include <newui/dockcontroller.h>
#include <newui/layout.h>
#include <newui/runloop.h>
#include <newui/uiinputmanager.h>
#include <newui/utils.h>

#include <filesystem>

namespace codetools
{
    using CodeToolsVsix::CppEditor;
    using CodeToolsVsix::InlineEditField;
    using CodeToolsVsix::RenameRefusal;
    using CodeToolsVsix::RenameStart;
    using CodeToolsVsix::SymbolPlace;
    using CodeToolsVsix::SymbolReferences;
    using CodeToolsVsix::SymbolRename;
    using CodeToolsVsix::SymbolUsePlace;

    void ReferencesController::bind(IdeContext& context, std::vector<LanguageController*> languages)
    {
        context_ = &context;
        languages_ = std::move(languages);
        model_ = createOwned<ReferencesModel>();
        auto* dockPanel = new newui::Panel("references", "References", newui::PanelBody::Fill);
        panel_ = new ReferencesPanel(*model_);
        panel_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        dockPanel->body().addChild(panel_);
        connect(panel_->onFreeing(), [this](newui::Component&) {
            panel_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(panel_->onOpen, [this](ReferencesPanel&, std::size_t position) {
            model_->setCurrent(position);
            open(model_->use(position));
            return newui::SyncReturn::Handled;
        });
        connect(panel_->onEscape, [this](ReferencesPanel&) {
            onEscape(*this);
            return newui::SyncReturn::Handled;
        });
        connect(panel_->onApply, [this](ReferencesPanel&) {
            if (model_->shown() != nullptr && model_->shown()->rename)
            {
                const SymbolRename rename = *model_->shown()->rename;
                std::string error;
                if (apply(rename, error))
                {
                    model_->removeShown();
                }
                else
                {
                    say((rename.ofText ? "Not replaced: " : "Not renamed: ") + error);
                }
            }
            return newui::SyncReturn::Handled;
        });
        newui::PanelSpec spec;
        spec.id = "references";
        spec.title = "References";
        spec.side = newui::DockSide::Bottom;
        spec.panel = dockPanel;
        context.docks->add(spec);

        context.commands->add(mcpSafe({"view.references", [this]() {
            context_->docks->showPanel("references");
            if (panel_ != nullptr)
            {
                panel_->takeFocus();
            }
        }}));
        context.commands->add(mcpSafe({"edit.findReferences", [this]() { findReferences(); }, [this]() { return activeEditor() != nullptr; },
                                       newui::vkF12, newui::kmShift}));
        // F2 is a name's in other views too (diagrams, the menu designer, the explorer): only from the text.
        context.commands->add(mcpSafe({"edit.rename", [this]() { beginRename(); },
                                       [this]() {
                                           const CppEditor* editor = activeEditor();
                                           return editor != nullptr && editor->textControl()->isFocused();
                                       },
                                       newui::vkF2}));
        context.commands->add(mcpSafe({"references.next", [this]() { step(1); }, [this]() { return !model_->empty(); }, newui::vkF8}));
        context.commands->add(mcpSafe({"references.previous", [this]() { step(-1); }, [this]() { return !model_->empty(); }, newui::vkF8,
                                       newui::kmShift}));
        connect(context.documents->classEdits().onChanged, [this](newui::Model&) {
            reportChecks();
            return newui::SyncReturn::Ignored;
        });
        connect(newui::UIInputManager::instance().keyClaimed,
                [this](newui::UIInputManager&, const newui::View*, std::uint32_t keyMask, std::uint32_t key, bool& claimed) {
                    if (key == newui::vkF2 && keyMask == newui::kmUndefined && !context_->commands->enabled("edit.rename"))
                    {
                        claimed = true;   // the focused view's
                        return newui::SyncReturn::Handled;
                    }
                    return newui::SyncReturn::Ignored;
                });
    }

    void ReferencesController::showPanel()
    {
        context_->docks->showPanel("references");
    }

    void ReferencesController::addAbove(newui::SubView* view)
    {
        newui::View* body = panel_->parent();
        body->addChild(view);
        body->reorderChild(view, 0);
    }

    void ReferencesController::shutdown()
    {
        ++question_;
        closeBox();
        if (context_ != nullptr)
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void ReferencesController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void ReferencesController::say(const std::string& message) const
    {
        OutputController::append(message);
        if (context_->status)
        {
            context_->status(message);
        }
    }

    CppEditor* ReferencesController::activeEditor() const
    {
        auto* editor = dynamic_cast<CppEditor*>(context_->documents->tabs().activeEditor());
        if (editor == nullptr || editor->textControl() == nullptr)
        {
            return nullptr;
        }
        for (const LanguageController* language : languages_)
        {
            if (language->handles(*editor))
            {
                return editor;
            }
        }
        return nullptr;
    }

    LanguageController* ReferencesController::languageFor(const std::string& path) const
    {
        for (LanguageController* language : languages_)
        {
            if (language->handlesFile(path))
            {
                return language;
            }
        }
        return nullptr;
    }

    std::string ReferencesController::textOf(const std::string& path) const
    {
        return context_->documents->classEdits().textOf(std::filesystem::u8path(path).make_preferred().wstring());
    }

    bool ReferencesController::placeAtCaret(SymbolPlace& place) const
    {
        const CppEditor* editor = activeEditor();
        if (editor == nullptr)
        {
            return false;
        }
        if (!editor->analyzes())
        {
            context_->status("Off for this large file: Turn on, above its text, brings it back");
            return false;
        }
        const newui::text::PieceTree text = editor->textControl()->model().snapshot();
        const std::size_t caret = editor->textControl()->controller().cursors().front().caret;
        place.path = newui::wideToUtf8(context_->documents->tabs().activePath());
        place.text = newui::utf16ToUtf8(text.substring(0, text.length()));
        place.offset = newui::utf16ToUtf8(text.substring(0, caret)).size();
        return true;
    }

    bool ReferencesController::findReferences()
    {
        SymbolPlace place;
        if (!placeAtCaret(place))
        {
            return false;
        }
        LanguageController* language = languageFor(place.path);
        if (language == nullptr)
        {
            return false;
        }
        model_->setBusy("Searching...");
        context_->docks->showPanel("references");
        language->references(place, [this, question = ++question_](const SymbolReferences& found) {
            if (question != question_)
            {
                return;
            }
            model_->setBusy("");
            if (!found.error.empty())
            {
                say("Find All References: " + found.error);
                return;
            }
            model_->add({ found });
            context_->status(model_->summary());
        });
        return true;
    }

    void ReferencesController::open(const SymbolUsePlace* use)
    {
        if (use == nullptr)
        {
            return;
        }
        const std::size_t position = model_->current() ? *model_->current() : 0;
        CodeToolsVsix::NativeEditor* editor =
            context_->documents->openAt(std::filesystem::u8path(use->file).make_preferred().wstring(), use->line, use->column);
        if (editor != nullptr)
        {
            context_->status(std::to_string(position + 1) + " of " + std::to_string(model_->visible().size()) + ": " + use->lineText);
        }
    }

    void ReferencesController::step(int direction)
    {
        const SymbolUsePlace* use = model_->step(direction);
        if (use != nullptr)
        {
            const SymbolUsePlace target = *use;
            open(&target);
        }
    }

    bool ReferencesController::beginRename()
    {
        SymbolPlace place;
        if (!placeAtCaret(place))
        {
            return false;
        }
        LanguageController* language = languageFor(place.path);
        if (language == nullptr)
        {
            return false;
        }
        closeBox();
        language->prepareRename(place, [this, place, question = ++question_](const RenameStart& start) {
            if (question != question_)
            {
                return;
            }
            showBox(place, start);
        });
        return true;
    }

    newui::Rect ReferencesController::boxRect() const
    {
        const newui::TextController& controller = editor_->textControl()->controller();
        const newui::Rect from = controller.documentRectAt(nameAt_);
        const newui::Rect to = controller.documentRectAt(nameAt_ + nameLength_);
        const newui::Rect area = controller.textArea();
        const float left = area.left() + from.left() - controller.scrollOffsetX();
        const float top = area.top() + from.top() - controller.scrollOffsetY();
        const float wanted = from.size().height + 2.0f * kBoxPadding;
        const float height = wanted > kMinBoxHeight ? wanted : kMinBoxHeight;
        const float width = to.left() > from.left() ? to.left() - from.left() : 0.0f;
        return newui::Rect(left - kBoxPadding, top - (height - from.size().height) * 0.5f, width + 40.0f, height);
    }

    void ReferencesController::showBox(const SymbolPlace& place, const RenameStart& start)
    {
        CppEditor* editor = activeEditor();
        SymbolPlace now;
        if (editor == nullptr || !placeAtCaret(now) || now.path != place.path || now.text != place.text)
        {
            return;   // another tab, or typed on
        }
        if (start.refusal && start.length == 0)
        {
            say("Can't rename: " + start.refusal->text());   // nothing to put a box over
            return;
        }
        editor_ = editor;
        renaming_ = place;
        renaming_.offset = start.offset;
        nameAt_ = newui::utf8ToUtf16(place.text.substr(0, start.offset)).size();
        nameLength_ = newui::utf8ToUtf16(place.text.substr(start.offset, start.length)).size();
        newui::TextFoldingControl* text = editor->textControl();
        box_ = new InlineEditField();
        box_->setName("renameBox");
        text->addChild(box_);
        boxConnections_.clear();
        // The tab may close with the box open.
        boxConnections_.emplace_back(box_->onFreeing().add([this](newui::Component&) {
            box_ = nullptr;
            editor_ = nullptr;
            return newui::SyncReturn::Ignored;
        }));
        boxConnections_.emplace_back(box_->field()->onKeyPreview.add([this](newui::TextField&, std::uint32_t mask, int, int, std::uint32_t key) {
            if (key == newui::vkReturn)
            {
                preview_ = (mask & newui::kmShift) != 0;
            }
            return newui::SyncReturn::Ignored;
        }));
        boxConnections_.emplace_back(box_->onCommitted.add([this](InlineEditField&, const std::string& typed) {
            newui::RunLoop::current().post(this, [this, typed]() { commit(typed, preview_); });
            return newui::SyncReturn::Handled;
        }));
        boxConnections_.emplace_back(box_->onCancelled.add([this](InlineEditField&) {
            newui::RunLoop::current().post(this, [this]() { closeBox(); });
            return newui::SyncReturn::Handled;
        }));
        boxConnections_.emplace_back(text->onScrollOffsetChanged.add([this](newui::View&, const newui::Point&) {
            newui::RunLoop::current().post(this, [this]() {   // after the text took the offset
                if (box_ != nullptr && box_->editing())
                {
                    box_->moveTo(boxRect());
                }
            });
            return newui::SyncReturn::Ignored;
        }));
        preview_ = false;
        box_->begin(boxRect(), start.placeholder, false, false, InlineEditField::Leaving::Cancels);
        if (start.refusal)
        {
            box_->showError(start.refusal->text());
            say("Can't rename: " + start.refusal->text());
        }
        else
        {
            context_->status("Rename " + start.placeholder + ": Enter renames every use, Shift+Enter lists the changes first, Escape cancels");
        }
    }

    void ReferencesController::closeBox()
    {
        boxConnections_.clear();
        InlineEditField* box = box_;
        box_ = nullptr;
        editor_ = nullptr;
        if (box != nullptr)
        {
            box->cancel();
            box->free();
        }
    }

    void ReferencesController::commit(const std::string& newName, bool preview)
    {
        LanguageController* language = languageFor(renaming_.path);
        if (box_ == nullptr || language == nullptr)
        {
            return;
        }
        context_->status("Renaming to " + newName + "...");
        SymbolPlace place = renaming_;
        place.text = textOf(place.path);
        if (place.text != renaming_.text)
        {
            closeBox();
            say("Not renamed: the text changed");
            return;
        }
        language->rename(place, newName, [this, preview, question = ++question_](const SymbolRename& rename) {
            if (question == question_)
            {
                renamed(rename, preview);
            }
        });
    }

    void ReferencesController::refused(const RenameRefusal& refusal, const std::string& typed)
    {
        say("Not renamed: " + refusal.text());
        if (box_ == nullptr)
        {
            return;
        }
        // The box stays, with what was typed, for another try.
        box_->begin(boxRect(), typed, false, true, InlineEditField::Leaving::Cancels);
        box_->showError(refusal.text());
    }

    void ReferencesController::renamed(const SymbolRename& rename, bool preview)
    {
        if (rename.refusal)
        {
            refused(*rename.refusal, rename.newName);
            return;
        }
        if (preview)
        {
            closeBox();
            ReferencesModel::Search search;
            search.found = rename.preview();
            search.rename = rename;
            model_->add(std::move(search));
            context_->docks->showPanel("references");
            context_->status(model_->summary());
            return;
        }
        std::string error;
        if (!apply(rename, error))
        {
            refused(RenameRefusal{ error }, rename.newName);
            return;
        }
        closeBox();
    }

    void ReferencesController::reportChecks()
    {
        const CodeToolsVsix::ClassEdits& edits = context_->documents->classEdits();
        if (checked_ == 0 || edits.checking(checked_))
        {
            return;
        }
        const std::vector<CodeToolsVsix::EditDiagnostic> found = edits.diagnosticsOf(checked_);
        checked_ = 0;
        std::size_t errors = 0;
        const CodeToolsVsix::EditDiagnostic* first = nullptr;
        for (const CodeToolsVsix::EditDiagnostic& d : found)
        {
            errors += d.isError ? 1 : 0;
            first = first == nullptr && d.isError ? &d : first;
        }
        if (first != nullptr)
        {
            say("The " + checkedName_ + " made " + std::to_string(errors) + (errors == 1 ? " new error: " : " new errors, first: ") +
                std::filesystem::path(first->path).filename().u8string() + ":" + std::to_string(first->line) + ": " + first->message +
                " (Undo Last Class Edit takes it back)");
        }
    }

    bool ReferencesController::apply(const SymbolRename& rename, std::string& error)
    {
        for (const auto& [path, text] : rename.texts)
        {
            if (textOf(path) != text)
            {
                error = std::filesystem::u8path(path).filename().u8string() + " changed since this was worked out: try again";
                return false;
            }
        }
        if (!context_->documents->classEdits().apply(rename.edit, error))
        {
            return false;
        }
        checked_ = context_->documents->classEdits().lastEditId();
        checkedName_ = rename.ofText ? "replacement" : "rename to " + rename.newName;
        context_->documents->tabs().refreshTitles();
        const std::size_t files = rename.edit.files.size();
        std::string message = std::string(rename.ofText ? "Replaced " : "Renamed ") + rename.oldName + (rename.ofText ? " with " : " to ") + rename.newName + ": " + std::to_string(rename.changes.size()) +
                              (rename.changes.size() == 1 ? " place in " : " places in ") + std::to_string(files) + (files == 1 ? " file" : " files");
        if (!rename.notes.empty())
        {
            message += "; " + std::to_string(rename.notes.size()) + (rename.notes.size() == 1 ? " place" : " places") + " may need a look (see Output)";
        }
        for (const std::string& note : rename.notes)
        {
            OutputController::append("  " + note);
        }
        say(message);
        return true;
    }
}
