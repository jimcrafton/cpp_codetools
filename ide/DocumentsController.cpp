#include "DocumentsController.h"

#include "CommandsController.h"

#include <ClassDiagramEditor.h>
#include <ClassEdits.h>
#include <CppClassEditBackend.h>
#include <ProblemList.h>
#include <CppEditor.h>
#include <DesignerEditor.h>

#ifdef CPPTOOLS_GUI_AUTOMATION
#include <newui/automation.h>
#endif
#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/layout.h>
#include <newui/mouse_constants.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <commdlg.h>

#include <algorithm>
#include <filesystem>

using namespace CodeToolsVsix;

namespace codetools
{
    namespace
    {
        // A new editor in a child window of `parent`, built on the UI thread; its tab page sizes it once laid out.
        std::unique_ptr<NativeEditor> makeEditor(DocumentType type, HWND parent)
        {
            constexpr int kInitialSize = 100;
            std::unique_ptr<NativeEditor> editor;
            if (type == DocumentType::ClassDiagram)
            {
                editor = std::make_unique<ClassDiagramEditor>(parent, 0, 0, kInitialSize, kInitialSize);
            }
            else if (type == DocumentType::Designer)
            {
                auto designer = std::make_unique<DesignerEditor>(parent, 0, 0, kInitialSize, kInitialSize);
                designer->installDialogPrompts();
                editor = std::move(designer);
            }
            else
            {
                editor = std::make_unique<CppEditor>(parent, 0, 0, kInitialSize, kInitialSize);
            }
            return editor->windowHandle() != nullptr ? std::move(editor) : nullptr;
        }

        std::wstring showSaveDialog(HWND owner, const std::wstring& suggested)
        {
            wchar_t path[MAX_PATH] = L"";
            const std::wstring name = std::filesystem::path(suggested).filename().wstring();
            if (name.size() < std::size(path))
            {
                std::copy(name.begin(), name.end(), path);
            }
            const std::wstring folder = std::filesystem::path(suggested).parent_path().wstring();
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = owner;
            ofn.lpstrFilter = L"Class diagrams (*.ctdiagram)\0*.ctdiagram\0All Files\0*.*\0";
            ofn.lpstrDefExt = L"ctdiagram";
            ofn.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
            ofn.lpstrFile = path;
            ofn.nMaxFile = static_cast<DWORD>(std::size(path));
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
            return GetSaveFileNameW(&ofn) ? std::wstring(path) : std::wstring();
        }

        std::wstring showOpenDialog(HWND owner)
        {
            wchar_t path[MAX_PATH] = L"";
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = owner;
            ofn.lpstrFilter = L"All Files\0*.*\0";
            ofn.lpstrFile = path;
            ofn.nMaxFile = static_cast<DWORD>(std::size(path));
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            return GetOpenFileNameW(&ofn) ? std::wstring(path) : std::wstring();
        }
    }

    DocumentsController::DocumentsController(newui::SubView& area)
    {
        classEdits_ = createOwned<ClassEdits>();
        classEdits_->addBackend(std::make_unique<CppClassEditBackend>());
        tabs_ = new DocumentTabs([this](DocumentType type, HWND parent) {
            std::unique_ptr<NativeEditor> editor = makeEditor(type, parent);
#ifdef CPPTOOLS_GUI_AUTOMATION
            // Each tab's editor has a RootView of its own; a driver finds its views only if it is exposed too.
            if (editor && editor->automationRootView() != nullptr)
            {
                newui::Automation::expose(*editor->automationRootView());
            }
#endif
            if (auto* cpp = dynamic_cast<CppEditor*>(editor.get()); cpp != nullptr && cpp->textControl() != nullptr)
            {
                // The caret is the text control's; the handler goes with it.
                cpp->textControl()->caret().onPositionChanged.add([this, cpp](newui::text::Caret&) {
                    if (tabs_->activeEditor() != cpp)
                    {
                        return newui::SyncReturn::Ignored;
                    }
                    NativeEditor::ViewPosition position;
                    if (cpp->viewPosition(position))
                    {
                        onActiveCaretLine(*this, tabs_->activePath(), position.line);
                    }
                    return newui::SyncReturn::Ignored;
                });
                cpp->textControl()->onMouseDown.add([this, cpp](newui::View&, const newui::Point&, std::uint32_t buttons, std::uint32_t) {
                    if ((buttons & newui::mbmRightButton) != 0 && onEditorContextMenu)
                    {
                        newui::RunLoop::current().post(this, [this, cpp]() {
                            // The editor may have closed since.
                            for (std::size_t i = 0; i < tabs_->count(); ++i)
                            {
                                if (tabs_->editorAt(i) == cpp && onEditorContextMenu)
                                {
                                    onEditorContextMenu(*cpp);
                                    return;
                                }
                            }
                        });
                    }
                    return newui::SyncReturn::Ignored;
                });
            }
            if (auto* diagram = dynamic_cast<ClassDiagramEditor*>(editor.get()); diagram != nullptr && diagram->view() != nullptr)
            {
                if (classView_ != nullptr)
                {
                    diagram->view()->setSource(classView_);
                }
                connect(diagram->view()->onViewWanted, [this](ClassDiagramView& sender, classmodel::DiagramView& view, bool& found) {
                    onDiagramViewWanted.syncCallFirst(*this, sender.path(), view, found);
                    return newui::SyncReturn::Handled;
                });
                connect(diagram->view()->onViewChanged, [this](ClassDiagramView& sender) {
                    onDiagramViewChanged(*this, sender.path(), sender.model().document().view);
                    return newui::SyncReturn::Handled;
                });
                connect(diagram->view()->onOpenLocation, [this](ClassDiagramView&, const std::string& path, std::size_t line, bool activate) {
                    showDeclaration(path, line, activate);
                    return newui::SyncReturn::Handled;
                });
                connect(diagram->view()->onUndoWanted, [this](ClassDiagramView&) {
                    // Not from inside the key press: the undo may close tabs.
                    newui::RunLoop::current().post(this, [this]() { undoClassEdit(); });
                    return newui::SyncReturn::Handled;
                });
                connect(diagram->view()->onMemberEdit, [this](ClassDiagramView&, const MemberEditRequest& request) {
                    requestMemberEdit(request);
                    return newui::SyncReturn::Handled;
                });
                connect(diagram->view()->onBackendWanted, [this](ClassDiagramView&, const std::string& language, const ClassEditBackend*& backend) {
                    backend = classEdits_->backendFor(language);
                    return newui::SyncReturn::Handled;
                });
                connect(diagram->view()->onCommentWanted, [this](ClassDiagramView&, const std::string& classId, const std::string& memberId,
                                                                 std::string& text) {
                    text = classEdits_->commentOf(classId, memberId);
                    return newui::SyncReturn::Handled;
                });
            }
            // A problem in the Designer's controller header opens that header at the line.
            if (auto* designer = dynamic_cast<DesignerEditor*>(editor.get()))
            {
                designer->setOpenLocationHandler([this](const std::wstring& path, std::size_t line, std::size_t column) {
                    return openAt(path, line, column) != nullptr;
                });
                if (DesignerView* view = designer->designer())
                {
                    connect(view->onFindClassHeader, [this](DesignerView&, const std::string& documentPath,
                                                            const std::string& className, std::string& header) {
                        onFindClassHeader.syncCallFirst(*this, documentPath, className, header);
                        return newui::SyncReturn::Handled;
                    });
                    connect(view->onAskClaude, [this](DesignerView& sender, const std::string& text) {
                        for (std::size_t i = 0; i < tabs_->count(); ++i)
                        {
                            auto* tab = dynamic_cast<DesignerEditor*>(tabs_->editorAt(i));
                            if (tab != nullptr && tab->designer() == &sender)
                            {
                                onDesignerAskClaude(*this, tabs_->pathAt(i), text);
                                break;
                            }
                        }
                        return newui::SyncReturn::Handled;
                    });
                }
            }
            return editor;
        });
        tabs_->setName("documentTabs");
        tabs_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        tabs_->style().setBackgroundRole("WindowBackground");
        area.addChild(tabs_);
        tabs_->setActiveSourceHandler([this](const std::wstring& path) {
            onActiveSourceChanged(*this, path);
        });
    }

    void DocumentsController::bind(IdeContext& context)
    {
        context_ = &context;
        classEdits_->setRunLoop(&newui::RunLoop::current());
        connect(classEdits_->onEditorWanted, [this](ClassEdits&, const std::wstring& path, bool& opened, NativeEditor*& editor) {
            if (const std::optional<std::size_t> open = tabs_->find(path))
            {
                editor = tabs_->editorAt(*open);
                return newui::SyncReturn::Handled;
            }
            editor = tabs_->openInBackground(path, typeFor(path));
            opened = editor != nullptr;
            return newui::SyncReturn::Handled;
        });
        connect(classEdits_->onOpenEditorWanted, [this](ClassEdits&, const std::wstring& path, NativeEditor*& editor) {
            const std::optional<std::size_t> open = tabs_->find(path);
            editor = open ? tabs_->editorAt(*open) : nullptr;
            return newui::SyncReturn::Handled;
        });
        connect(classEdits_->onTabDone, [this](ClassEdits&, const std::wstring& path) {
            if (const std::optional<std::size_t> open = tabs_->find(path))
            {
                tabs_->close(*open);
            }
            return newui::SyncReturn::Handled;
        });
        connect(classEdits_->onChanged, [this](newui::Model&) {
            tabs_->refreshTitles();
            showEditDiagnostics();
            return newui::SyncReturn::Handled;
        });
        context.commands->add({"edit.undoClassEdit", [this]() { undoClassEdit(); }, [this]() { return classEdits_->canUndo(); }});
        tabs_->setChangedOnDiskHandler([this](const std::wstring& path) {
            const std::string text = newui::wideToUtf8(path) + "\n\nThis file was changed outside the editor and you have unsaved edits.\n"
                                     "Reload it and lose your edits?";
            return newui::Dialog::showMessageBox(context_->frame->frameHandle(), text, "codetools",
                                                 newui::MessageBoxButtons::YesNo, newui::MessageBoxIcon::Warning) == newui::DialogResult::Yes;
        });

        CommandsController& commands = *context.commands;
        commands.add({"file.openFile", [this]() {
            const std::wstring path = showOpenDialog(context_->frame->frameHandle());
            if (!path.empty())
            {
                open(path);
            }
        }, {}, newui::vkLetterO, newui::kmCtrl});
        commands.add(mcpSafe({"file.save", [this]() { saveActive(); }, [this]() { return tabs_->activeEditor() != nullptr; }, newui::vkLetterS, newui::kmCtrl}));
        commands.add({"file.closeTab", [this]() { closeActive(); }, [this]() { return tabs_->count() > 0; }, newui::vkLetterW, newui::kmCtrl});
    }

    bool DocumentsController::undoClassEdit()
    {
        const std::string label = classEdits_->undoLabel();
        std::string error;
        const bool undone = classEdits_->undo(error);
        if (context_ != nullptr && context_->status)
        {
            context_->status(undone ? "Undid \"" + label + "\"" : error);
        }
        return undone;
    }

    bool DocumentsController::requestMemberEdit(const MemberEditRequest& request)
    {
        std::string error;
        const bool applied = classEdits_->request(request, error);
        if (!applied && context_ != nullptr && context_->status)
        {
            context_->status(error);
        }
        return applied;
    }

    void DocumentsController::showEditDiagnostics()
    {
        if (classEdits_->diagnosticsRun() == markedRun_)
        {
            return;
        }
        markedRun_ = classEdits_->diagnosticsRun();
        // By file: the editors mark them beside their own (as a build's are).
        std::map<std::wstring, std::vector<BuildProblem>> byFile;
        for (const EditDiagnostic& d : classEdits_->diagnostics())
        {
            byFile[newui::utf8ToWide(newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(d.path))))].push_back(BuildProblem{d.line, d.column, d.isError, d.message});
        }
        std::set<std::wstring> marked;
        for (std::size_t i = 0; i < tabs_->count(); ++i)
        {
            const std::wstring key = newui::utf8ToWide(newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(tabs_->pathAt(i)))));
            NativeEditor* editor = tabs_->editorAt(i);
            auto found = byFile.find(key);
            if (editor != nullptr && (found != byFile.end() || markedFiles_.count(key) != 0))
            {
                editor->showBuildProblems(kEditSource, markedRun_, found != byFile.end() ? found->second : std::vector<BuildProblem>());
            }
            if (found != byFile.end())
            {
                marked.insert(key);
            }
        }
        markedFiles_ = std::move(marked);
    }

    DocumentType DocumentsController::typeFor(const std::wstring& path)
    {
        const std::size_t dot = path.rfind(L'.');
        const std::string extension = dot != std::wstring::npos ? newui::toLowerCase(newui::wideToUtf8(path.substr(dot))) : std::string();
        if (extension == ".newui")
        {
            return DocumentType::Designer;
        }
        if (extension == ".ctdiagram")
        {
            return DocumentType::ClassDiagram;
        }
        return DocumentType::CppSource;
    }

    void DocumentsController::setClassView(ClassViewModel* classView)
    {
        classView_ = classView;
        connect(classView->onFreeing(), [this](newui::Component&) {
            classView_ = nullptr;
            return newui::SyncReturn::Handled;
        });
    }

    void DocumentsController::showDeclaration(const std::string& path, std::size_t line, bool activate)
    {
        const std::wstring wide = newui::utf8ToWide(path);
        if (activate)
        {
            openAt(wide, line, 1);
            return;
        }
        // Follow caret: only an editor already open on the file moves, and its tab stays where it is.
        for (std::size_t i = 0; i < tabs_->count(); ++i)
        {
            if (typeFor(tabs_->pathAt(i)) != DocumentType::CppSource ||
                newui::toLowerCase(newui::wideToUtf8(tabs_->pathAt(i))) != newui::toLowerCase(path))
            {
                continue;
            }
            const std::wstring position = std::to_wstring(line) + L":1";
            EditorCommandArgs args{};
            args.text1 = position.c_str();
            args.text1Length = position.size();
            tabs_->editorAt(i)->execCommand(EditorCommand::GotoLine, 0, &args);
        }
    }

    NativeEditor* DocumentsController::openNewDiagram(const std::wstring& path, const std::string& text, bool askName)
    {
        NativeEditor* editor = tabs_->openNew(path, DocumentType::ClassDiagram, [&text, &path](NativeEditor& made) {
            auto* diagram = dynamic_cast<ClassDiagramEditor*>(&made);
            return diagram != nullptr && diagram->loadNew(path, text);
        });
        if (editor == nullptr)
        {
            if (context_ != nullptr && context_->status)
            {
                context_->status("Couldn't make " + newui::wideToUtf8(path));
            }
            return nullptr;
        }
        if (askName)
        {
            unnamed_.push_back(path);
        }
        return editor;
    }

    std::wstring DocumentsController::savePathFor(std::size_t index) const
    {
        const std::wstring path = tabs_->pathAt(index);
        NativeEditor* editor = tabs_->editorAt(index);
        const bool askName = editor != nullptr && editor->isNewDocument() &&
                             std::find(unnamed_.begin(), unnamed_.end(), path) != unnamed_.end();
        if (!askName)
        {
            return path;
        }
        return showSaveDialog(context_ != nullptr && context_->frame != nullptr ? context_->frame->frameHandle() : nullptr, path);
    }

    NativeEditor* DocumentsController::open(const std::wstring& path)
    {
        return openAt(path, 0, 0);
    }

    NativeEditor* DocumentsController::openAt(const std::wstring& path, std::size_t line, std::size_t column)
    {
        if (path.empty())
        {
            return nullptr;
        }
        NativeEditor* editor = line > 0 ? tabs_->openAt(path, typeFor(path), line, column > 0 ? column : 1) : tabs_->open(path, typeFor(path));
        if (editor == nullptr && context_ != nullptr && context_->status)
        {
            context_->status("Couldn't open " + newui::wideToUtf8(path));
        }
        return editor;
    }

    void DocumentsController::highlight(NativeEditor& editor, std::size_t line, std::size_t endLine, std::size_t column, std::size_t endColumn)
    {
        const bool exact = column > 0 && endColumn > 0;
        const std::wstring span = exact
            ? std::to_wstring(line) + L":" + std::to_wstring(column) + L":" + std::to_wstring(endLine) + L":" + std::to_wstring(endColumn)
            : std::to_wstring(line) + L":" + std::to_wstring(endLine);
        EditorCommandArgs args{};
        args.text1 = span.c_str();
        args.text1Length = span.size();
        editor.execCommand(exact ? EditorCommand::HighlightSpan : EditorCommand::HighlightLines, 0, &args);
    }

    bool DocumentsController::saveAll()
    {
        bool ok = true;
        for (std::size_t i = 0; i < tabs_->count(); ++i)
        {
            NativeEditor* editor = tabs_->editorAt(i);
            // A new document is written only when it is saved itself (it may have no name yet).
            if (editor != nullptr && editor->isDirty() && !editor->isNewDocument() && !tabs_->pathAt(i).empty() && !save(i))
            {
                ok = false;
            }
        }
        return ok;
    }

    bool DocumentsController::save(std::size_t index)
    {
        NativeEditor* editor = tabs_->editorAt(index);
        const std::wstring old = tabs_->pathAt(index);
        const std::wstring path = savePathFor(index);
        if (editor != nullptr && path.empty() && !old.empty())
        {
            return false;   // Save As cancelled
        }
        if (editor == nullptr || path.empty() || !editor->save(path.c_str(), path.size()))
        {
            if (context_ != nullptr && context_->status)
            {
                context_->status("Couldn't save " + newui::wideToUtf8(path));
            }
            return false;
        }
        unnamed_.erase(std::remove(unnamed_.begin(), unnamed_.end(), old), unnamed_.end());
        tabs_->editorSaved(editor);
        return true;
    }

    std::size_t DocumentsController::indexOf(const NativeEditor* editor) const
    {
        std::size_t index = 0;
        while (index < tabs_->count() && tabs_->editorAt(index) != editor)
        {
            ++index;
        }
        return index;
    }

    bool DocumentsController::saveOrDiscard(const std::vector<NativeEditor*>& dirty)
    {
        if (dirty.empty())
        {
            return true;
        }
        if (asking_)
        {
            return false;
        }
        std::string text = dirty.size() == 1 ? "Save the changes to this file?\n" : "Save the changes to these " + std::to_string(dirty.size()) + " files?\n";
        for (std::size_t i = 0; i < dirty.size() && i < kMaxFilesNamed; ++i)
        {
            text += "\n" + newui::wideToUtf8(tabs_->pathAt(indexOf(dirty[i])));
        }
        if (dirty.size() > kMaxFilesNamed)
        {
            text += "\nand " + std::to_string(dirty.size() - kMaxFilesNamed) + " more";
        }
        asking_ = true;
        const newui::DialogResult answer = newui::Dialog::showMessageBox(context_->frame->frameHandle(), text, "codetools",
                                                                         newui::MessageBoxButtons::YesNoCancel, newui::MessageBoxIcon::Warning);
        asking_ = false;
        if (answer == newui::DialogResult::No)
        {
            return true;
        }
        if (answer != newui::DialogResult::Yes)
        {
            return false;
        }
        std::string failed;
        for (NativeEditor* editor : dirty)
        {
            // The message box runs the window's messages: a tab can have been closed (over MCP) or saved meanwhile.
            const std::size_t index = indexOf(editor);
            if (index < tabs_->count() && editor->isDirty() && !save(index))
            {
                failed += "\n" + newui::wideToUtf8(tabs_->pathAt(index));
            }
        }
        if (!failed.empty())
        {
            asking_ = true;
            newui::Dialog::showMessageBox(context_->frame->frameHandle(), "Couldn't save, so nothing was closed:\n" + failed, "codetools",
                                          newui::MessageBoxButtons::Ok, newui::MessageBoxIcon::Error);
            asking_ = false;
        }
        return failed.empty();
    }

    bool DocumentsController::closeActive()
    {
        NativeEditor* editor = tabs_->activeEditor();
        if (editor == nullptr)
        {
            return tabs_->closeActive();
        }
        if (editor->isDirty() && !editor->isUntouchedNewDocument() && !saveOrDiscard({editor}))
        {
            return false;
        }
        return tabs_->close(indexOf(editor));
    }

    std::vector<NativeEditor*> DocumentsController::unsaved() const
    {
        std::vector<NativeEditor*> dirty;
        for (std::size_t i = 0; i < tabs_->count(); ++i)
        {
            if (NativeEditor* editor = tabs_->editorAt(i); editor != nullptr && editor->isDirty() && !editor->isUntouchedNewDocument())
            {
                dirty.push_back(editor);
            }
        }
        return dirty;
    }

    bool DocumentsController::mayCloseAll()
    {
        return saveOrDiscard(unsaved());
    }

    bool DocumentsController::saveActive()
    {
        NativeEditor* editor = tabs_->activeEditor();
        if (editor == nullptr)
        {
            return false;
        }
        const std::size_t index = indexOf(editor);
        const std::wstring old = tabs_->pathAt(index);
        const std::wstring path = savePathFor(index);
        if (path.empty())
        {
            return false;   // Save As cancelled
        }
        const bool saved = editor->save(path.c_str(), path.size());
        if (saved)
        {
            unnamed_.erase(std::remove(unnamed_.begin(), unnamed_.end(), old), unnamed_.end());
        }
        tabs_->editorSaved(editor);
        if (context_ != nullptr && context_->status)
        {
            context_->status((saved ? "Saved " : "Couldn't save ") + newui::wideToUtf8(path));
        }
        return saved;
    }

    void DocumentsController::closeAll()
    {
        tabs_->closeAll();
    }

    void DocumentsController::beforeDestruction()
    {
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        newui::Controller::beforeDestruction();
    }
}
