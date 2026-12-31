#include "DocumentsController.h"

#include "ClassEditReviewDialog.h"
#include "CommandsController.h"

#include "git/DiffView.h"
#include "git/HistoryView.h"
#include "git/MergeView.h"
#include "profile/ProfileSource.h"
#include "profile/ProfileView.h"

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
#include <newui/win32/nativehandles.h>

#include <commdlg.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>

using namespace CodeToolsVsix;

namespace codetools
{
    namespace
    {
        std::string fileName(const std::wstring& path)
        {
            return std::filesystem::path(path).filename().u8string();
        }

        // A new editor in a child window of `parent`, built on the UI thread; its tab page sizes it once laid out.
        std::unique_ptr<NativeEditor> makeEditor(DocumentType type, HWND parent)
        {
            constexpr int kInitialSize = 100;
            constexpr int kInitialDesignerSize = 1000;   // its splitters shrink their panes for good to fit a smaller one
            std::unique_ptr<NativeEditor> editor;
            if (type == DocumentType::ClassDiagram)
            {
                editor = std::make_unique<ClassDiagramEditor>(parent, 0, 0, kInitialSize, kInitialSize);
            }
            else if (type == DocumentType::Diff)
            {
                editor = std::make_unique<DiffEditor>(parent);
            }
            else if (type == DocumentType::Merge)
            {
                editor = std::make_unique<MergeEditor>(parent);
            }
            else if (type == DocumentType::Profile)
            {
                editor = std::make_unique<ProfileEditor>(parent);
            }
            else if (type == DocumentType::History)
            {
                editor = std::make_unique<HistoryEditor>(parent);
            }
            else if (type == DocumentType::Designer)
            {
                auto designer = std::make_unique<DesignerEditor>(parent, 0, 0, kInitialDesignerSize, kInitialDesignerSize, /*ownBar=*/false);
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
                connect(diagram->view()->onMemberEditNow, [this](ClassDiagramView&, const MemberEditRequest& request, std::string& error) {
                    if (!classEdits_->request(request, error) && error.empty())
                    {
                        error = "couldn't make the change";
                    }
                    return newui::SyncReturn::Handled;
                });
                connect(diagram->view()->onBackendWanted, [this](ClassDiagramView&, const std::string& language, const ClassEditBackend*& backend) {
                    backend = classEdits_->backendFor(language);
                    return newui::SyncReturn::Handled;
                });
                connect(diagram->view()->onMemberTextWanted, [this](ClassDiagramView&, const std::string& classId, const std::string& memberId,
                                                                    MemberText what, std::string& text) {
                    text = classEdits_->memberText(classId, memberId, what);
                    return newui::SyncReturn::Handled;
                });
            }
            if (auto* profile = dynamic_cast<ProfileEditor*>(editor.get()); profile != nullptr && profile->view() != nullptr)
            {
                connect(profile->view()->onOpenSource, [this](ProfileView&, const profile::Profile::SourceFile& file, std::size_t line) {
                    openProfiled(file, line);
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
            if (editor)
            {
                onEditorCreated(*this);
            }
            return editor;
        });
        tabs_->setName("documentTabs");
        tabs_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        tabs_->style().setBackgroundRole("WindowBackground");
        area.addChild(tabs_);
        strip_ = area.findView<newui::SubView>("classEditStrip");
        stripText_ = area.findView<newui::Label>("classEditStripText");
        stripUndo_ = area.findView<newui::Button>("classEditUndo");
        if (auto* saveAll = area.findView<newui::Button>("classEditSaveAll"))
        {
            connect(saveAll->onClick, [this](newui::Control&) {
                newui::RunLoop::current().post(this, [this]() { saveHiddenBuffers(); });
                return newui::SyncReturn::Handled;
            });
        }
        if (auto* review = area.findView<newui::Button>("classEditReview"))
        {
            connect(review->onClick, [this](newui::Control&) {
                newui::RunLoop::current().post(this, [this]() { reviewHiddenBuffers(); });
                return newui::SyncReturn::Handled;
            });
        }
        if (stripUndo_ != nullptr)
        {
            connect(stripUndo_->onClick, [this](newui::Control&) {
                newui::RunLoop::current().post(this, [this]() { undoClassEdit(); });
                return newui::SyncReturn::Handled;
            });
        }
        connect(tabs_->onHiddenChanged, [this](DocumentTabs&) {
            // Not inside the editor's own change: closing a clean one destroys it.
            newui::RunLoop::current().post(this, [this]() {
                closeCleanHidden();
                refreshStrip();
            });
            return newui::SyncReturn::Handled;
        });
        connect(tabs_->onHiddenChangedOnDisk, [this](DocumentTabs&, const std::wstring& path, bool& reload) {
            std::string from;
            reload = classEdits_->reloadHidden(path, from);
            if (reload && !from.empty() && context_ != nullptr && context_->status)
            {
                context_->status(fileName(path) + " changed on disk and was reloaded: \"" + from + "\" no longer changes it");
            }
            return newui::SyncReturn::Handled;
        });
        // The two questions about hidden buffers, as message boxes (one at a time).
        connect(tabs_->onHiddenSettleAsked, [this](DocumentTabs&, const std::string& question, DocumentTabs::SettleAnswer& answer) {
            if (asking_ || context_ == nullptr || context_->frame == nullptr)
            {
                return newui::SyncReturn(newui::SyncReturn::Ignored);
            }
            asking_ = true;
            const newui::DialogResult result = newui::Dialog::showMessageBox(context_->frame->frameHandle(), question, "codetools",
                                                                             newui::MessageBoxButtons::YesNoCancel, newui::MessageBoxIcon::Warning);
            asking_ = false;
            answer = result == newui::DialogResult::Yes  ? DocumentTabs::SettleAnswer::Save
                     : result == newui::DialogResult::No ? DocumentTabs::SettleAnswer::Discard
                                                         : DocumentTabs::SettleAnswer::Cancel;
            return newui::SyncReturn(newui::SyncReturn::Handled);
        });
        connect(classEdits_->onReloadAsked, [this](ClassEdits&, const std::wstring& path, const std::string& label, bool& reload) {
            if (asking_ || context_ == nullptr || context_->frame == nullptr)
            {
                return newui::SyncReturn(newui::SyncReturn::Ignored);
            }
            const std::string text = fileName(path) + " changed on disk.\n\nIt is one of the files \"" + label +
                                     "\" changed without opening them, and it was edited since. Reload the files of this edit that "
                                     "change on disk, and lose their unsaved text?";
            asking_ = true;
            reload = newui::Dialog::showMessageBox(context_->frame->frameHandle(), text, "codetools", newui::MessageBoxButtons::YesNo,
                                                   newui::MessageBoxIcon::Warning) == newui::DialogResult::Yes;
            asking_ = false;
            return newui::SyncReturn(newui::SyncReturn::Handled);
        });
        tabs_->setActiveSourceHandler([this](const std::wstring& path) {
            onActiveSourceChanged(*this, path);
        });
    }

    void DocumentsController::bind(IdeContext& context)
    {
        context_ = &context;
        classEdits_->setRunLoop(&newui::RunLoop::current());
        connect(classEdits_->onEditorWanted, [this](ClassEdits&, const std::wstring& path, bool& opened, NativeEditor*& editor) {
            if (NativeEditor* buffer = tabs_->bufferFor(path))
            {
                editor = buffer;   // a tab, or a hidden buffer (left hidden)
                return newui::SyncReturn::Handled;
            }
            editor = tabs_->openInBackground(path, typeFor(path));
            opened = editor != nullptr;
            return newui::SyncReturn::Handled;
        });
        connect(classEdits_->onOpenEditorWanted, [this](ClassEdits&, const std::wstring& path, NativeEditor*& editor) {
            editor = tabs_->bufferFor(path);
            return newui::SyncReturn::Handled;
        });
        connect(classEdits_->onHiddenEditorWanted, [this](ClassEdits&, const std::wstring& path, std::uint64_t id, const std::string& label,
                                                         NativeEditor*& editor) {
            editor = tabs_->openHidden(path, typeFor(path), id, label);
            return newui::SyncReturn::Handled;
        });
        connect(classEdits_->onNewEditorWanted, [this](ClassEdits&, const std::wstring& path, const std::wstring& text,
                                                      NativeEditor*& editor) {
            editor = tabs_->openNew(path, typeFor(path), [&path, &text](NativeEditor& made) { return made.loadNew(path, text); }, false);
            return newui::SyncReturn::Handled;
        });
        connect(classEdits_->onHiddenDone, [this](ClassEdits&, const std::wstring& path) {
            if (const std::optional<std::size_t> hidden = tabs_->findHidden(path))
            {
                tabs_->closeHidden(*hidden);
            }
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
            tabs_->refreshTitles();   // and with it the commands' state
            showEditDiagnostics();
            refreshStrip();
            return newui::SyncReturn::Handled;
        });
        connect(tabs_->onStateChanged, [this](DocumentTabs&) {
            context_->commands->invalidate();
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
        commands.add(withIcon("Images/icons/toolbar/open-file.svg", {"file.openFile", [this]() {
            const std::wstring path = showOpenDialog(newui::win32::toHWND(context_->frame->frameHandle()));
            if (!path.empty())
            {
                open(path);
            }
        }, {}, newui::vkLetterO, newui::kmCtrl}));
        commands.add(withIcon("Images/icons/toolbar/save.svg", mcpSafe({"file.save", [this]() { saveActive(); },
                              [this]() { return tabs_->activeEditor() != nullptr; }, newui::vkLetterS, newui::kmCtrl})));
        commands.add(withIcon("Images/icons/toolbar/save-all.svg", mcpSafe({"file.saveAll", [this]() {
            if (saveAll())
            {
                context_->status("Saved all files");
            }
        }, [this]() { return unsavedCount() > 0; }, newui::vkLetterS, newui::kmCtrl | newui::kmShift})));
        // No keys: Ctrl+Z, Ctrl+Y and Ctrl+F are the focused view's own (a text box's too). These act on the active document.
        commands.add(withIcon("Images/icons/toolbar/undo.svg", {"edit.undo", [this]() { undoActive(); }, [this]() { return canUndoActive(); }}));
        commands.add(withIcon("Images/icons/toolbar/redo.svg", {"edit.redo", [this]() {
            tabs_->activeEditor()->execCommand(EditorCommand::Redo, 0, nullptr);
        }, [this]() { return tabs_->activeEditor() != nullptr && tabs_->activeEditor()->canRedo(); }}));
        commands.add(withIcon("Images/icons/misc/search.svg", {"edit.find", [this]() { findInActive(); },
                              [this]() { return dynamic_cast<CppEditor*>(tabs_->activeEditor()) != nullptr; }}));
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
        // The tabs, then the hidden buffers (so a hidden one opened later shows them already).
        for (std::size_t i = 0; i < tabs_->count() + tabs_->hiddenCount(); ++i)
        {
            const bool tab = i < tabs_->count();
            const std::wstring path = tab ? tabs_->pathAt(i) : tabs_->hiddenPathAt(i - tabs_->count());
            const std::wstring key = newui::utf8ToWide(newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(path))));
            NativeEditor* editor = tab ? tabs_->editorAt(i) : tabs_->hiddenEditorAt(i - tabs_->count());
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
        if (extension == ProfileEditor::kExtension)
        {
            return DocumentType::Profile;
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

    NativeEditor* DocumentsController::openNewText(const std::wstring& path, const std::wstring& text)
    {
        if (tabs_->find(path))
        {
            return tabs_->open(path, typeFor(path));   // selects it
        }
        NativeEditor* editor = tabs_->openNew(path, typeFor(path), [&path, &text](NativeEditor& made) { return made.loadNew(path, text); });
        if (editor == nullptr && context_ != nullptr && context_->status)
        {
            context_->status("Couldn't make " + newui::wideToUtf8(path));
        }
        return editor;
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
        return showSaveDialog(context_ != nullptr && context_->frame != nullptr ? newui::win32::toHWND(context_->frame->frameHandle()) : nullptr, path);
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

    void DocumentsController::openProfiled(const profile::Profile::SourceFile& file, std::size_t line)
    {
        const SourceState state = sourceState(file);
        if (state == SourceState::Missing)
        {
            context_->status(file.path + " isn't on this computer");
            return;
        }
        const std::wstring path = std::filesystem::u8path(file.path).make_preferred().wstring();
        NativeEditor* editor = openAt(path, line, 1);
        if (editor != nullptr && (state == SourceState::Changed || editor->isDirty()))
        {
            context_->status(fileName(path) + " has changed since the recording: line " + std::to_string(line) + " may be another one now");
        }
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

    bool DocumentsController::canUndoActive() const
    {
        const NativeEditor* editor = tabs_->activeEditor();
        // What Ctrl+Z does in a class diagram.
        return dynamic_cast<const ClassDiagramEditor*>(editor) != nullptr ? classEdits_->canUndo() : editor != nullptr && editor->canUndo();
    }

    void DocumentsController::undoActive()
    {
        NativeEditor* editor = tabs_->activeEditor();
        if (dynamic_cast<ClassDiagramEditor*>(editor) != nullptr)
        {
            undoClassEdit();
        }
        else if (editor != nullptr)
        {
            editor->execCommand(EditorCommand::Undo, 0, nullptr);
        }
    }

    void DocumentsController::findInActive()
    {
        auto* editor = dynamic_cast<CppEditor*>(tabs_->activeEditor());
        if (editor == nullptr || !editor->execCommand(EditorCommand::Find, 0, nullptr))
        {
            return;
        }
        newui::RootView* root = editor->textControl() != nullptr ? editor->textControl()->rootView() : nullptr;
        if (root != nullptr && root->focusedSubView() != nullptr)
        {
            root->takeKeyboard(root->focusedSubView());   // asked for from outside the editor's window
        }
    }

    bool DocumentsController::saveAll()
    {
        bool ok = saveHiddenBuffers();
        for (std::size_t i = 0; i < tabs_->count(); ++i)
        {
            NativeEditor* editor = tabs_->editorAt(i);
            // A new document without a name yet is written only when it is saved itself; a class edit's new files have one.
            const bool unnamed = std::find(unnamed_.begin(), unnamed_.end(), tabs_->pathAt(i)) != unnamed_.end();
            if (editor != nullptr && editor->isDirty() && !(editor->isNewDocument() && unnamed) && !tabs_->pathAt(i).empty() && !save(i))
            {
                ok = false;
            }
        }
        return ok;
    }

    bool DocumentsController::saveFile(const std::wstring& path)
    {
        const auto key = [](const std::wstring& p) { return newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(p))); };
        for (std::size_t i = 0; i < tabs_->count(); ++i)
        {
            if (tabs_->editorAt(i) != nullptr && tabs_->editorAt(i)->isDirty() && key(tabs_->pathAt(i)) == key(path))
            {
                return save(i);
            }
        }
        return true;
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
        std::string note;
        if (editor == nullptr || path.empty() || !write(*editor, path, note))
        {
            if (context_ != nullptr && context_->status)
            {
                context_->status("Couldn't save " + newui::wideToUtf8(path));
            }
            return false;
        }
        unnamed_.erase(std::remove(unnamed_.begin(), unnamed_.end(), old), unnamed_.end());
        tabs_->editorSaved(editor);
        if (!note.empty() && context_ != nullptr && context_->status)
        {
            context_->status("Saved " + newui::wideToUtf8(path) + " (" + note + ")");
        }
        onSaved(*this, newui::wideToUtf8(path));
        return true;
    }

    bool DocumentsController::write(NativeEditor& editor, const std::wstring& path, std::string& note)
    {
        onBeforeSave(*this, editor, path, note);
        return editor.save(path.c_str(), path.size());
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
        return settleHiddenBuffers() && saveOrDiscard(unsaved());
    }

    std::size_t DocumentsController::unsavedCount() const
    {
        std::size_t count = unsaved().size();
        for (std::size_t i = 0; i < tabs_->hiddenCount(); ++i)
        {
            count += tabs_->hiddenEditorAt(i)->isDirty() ? 1 : 0;
        }
        return count;
    }

    namespace
    {
        std::wstring diskText(const std::wstring& path)
        {
            std::ifstream in(std::filesystem::path(path), std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (bytes.compare(0, 3, "\xEF\xBB\xBF") == 0)
            {
                bytes.erase(0, 3);
            }
            return newui::utf8ToWide(bytes);
        }

    }

    std::string DocumentsController::stripText() const
    {
        // The newest edit with unsaved hidden buffers, and how many more the older ones hold.
        std::uint64_t newest = 0;
        std::string label;
        std::size_t files = 0;
        std::size_t olderFiles = 0;
        std::set<std::uint64_t> older;
        for (std::size_t i = 0; i < tabs_->hiddenCount(); ++i)
        {
            if (!tabs_->hiddenEditorAt(i)->isDirty())
            {
                continue;
            }
            const std::uint64_t group = tabs_->hiddenGroupAt(i);
            if (group > newest)
            {
                if (newest != 0)
                {
                    older.insert(newest);
                    olderFiles += files;
                }
                newest = group;
                label = tabs_->hiddenLabelAt(i);
                files = 0;
            }
            if (group == newest)
            {
                ++files;
            }
            else
            {
                older.insert(group);
                ++olderFiles;
            }
        }
        if (newest == 0)
        {
            return std::string();
        }
        std::string text = label + ": " + std::to_string(files) + (files == 1 ? " file" : " files") + " changed, unsaved";
        if (!older.empty())
        {
            text += " (and " + std::to_string(olderFiles) + " from " + std::to_string(older.size()) +
                    (older.size() == 1 ? " earlier edit)" : " earlier edits)");
        }
        if (!classEdits_->hasEdit(newest))
        {
            text += "; too old to undo";
        }
        return text;
    }

    void DocumentsController::refreshStrip()
    {
        if (strip_ == nullptr)
        {
            return;
        }
        const std::string text = stripText();
        if (stripText_ != nullptr)
        {
            stripText_->setText(text);
        }
        if (stripUndo_ != nullptr)
        {
            // Undo is Undo Last Class Edit: only while the newest edit is the strip's.
            std::uint64_t newest = 0;
            for (std::size_t i = 0; i < tabs_->hiddenCount(); ++i)
            {
                if (tabs_->hiddenEditorAt(i)->isDirty() && tabs_->hiddenGroupAt(i) > newest)
                {
                    newest = tabs_->hiddenGroupAt(i);
                }
            }
            stripUndo_->setEnabled(newest != 0 && classEdits_->lastEditId() == newest);
        }
        if (strip_->isVisible() != !text.empty())
        {
            strip_->setVisible(!text.empty());
            if (newui::View* area = strip_->parent())
            {
                area->updateLayout();
            }
        }
    }

    void DocumentsController::closeCleanHidden()
    {
        for (std::size_t i = tabs_->hiddenCount(); i > 0; --i)
        {
            NativeEditor* editor = tabs_->hiddenEditorAt(i - 1);
            std::wstring text;
            // Clean, or back to the file's text by hand (an undo in a tab that was hidden before).
            if (!editor->isDirty() || (editor->documentText(text) && text == diskText(tabs_->hiddenPathAt(i - 1))))
            {
                tabs_->closeHidden(i - 1);
            }
        }
    }

    bool DocumentsController::saveHiddenBuffers()
    {
        std::vector<NativeEditor*> editors;
        std::vector<std::wstring> paths;
        std::set<std::uint64_t> groups;
        for (std::size_t i = 0; i < tabs_->hiddenCount(); ++i)
        {
            if (tabs_->hiddenEditorAt(i)->isDirty())
            {
                editors.push_back(tabs_->hiddenEditorAt(i));
                paths.push_back(tabs_->hiddenPathAt(i));
                groups.insert(tabs_->hiddenGroupAt(i));
            }
        }
        std::string failed;
        std::size_t saved = 0;
        for (std::size_t i = 0; i < editors.size(); ++i)
        {
            std::string note;
            if (write(*editors[i], paths[i], note))
            {
                tabs_->editorSaved(editors[i]);
                onSaved(*this, newui::wideToUtf8(paths[i]));
                ++saved;
            }
            else
            {
                failed += (failed.empty() ? "" : ", ") + fileName(paths[i]);
            }
        }
        // The open tabs the same edits changed.
        for (std::uint64_t group : groups)
        {
            for (const std::wstring& path : classEdits_->filesOf(group))
            {
                const std::optional<std::size_t> open = tabs_->find(path);
                if (open && tabs_->editorAt(*open)->isDirty())
                {
                    if (save(*open))
                    {
                        ++saved;
                    }
                    else
                    {
                        failed += (failed.empty() ? "" : ", ") + fileName(path);
                    }
                }
            }
        }
        if (context_ != nullptr && context_->status && (saved > 0 || !failed.empty()))
        {
            context_->status(failed.empty() ? "Saved " + std::to_string(saved) + (saved == 1 ? " file" : " files")
                                            : "Couldn't save " + failed);
        }
        closeCleanHidden();
        refreshStrip();
        return failed.empty();
    }

    void DocumentsController::reviewHiddenBuffers()
    {
        std::vector<ClassEditReviewDialog::File> files;
        for (std::size_t i = 0; i < tabs_->hiddenCount(); ++i)
        {
            NativeEditor* editor = tabs_->hiddenEditorAt(i);
            ClassEditReviewDialog::File file;
            file.path = tabs_->hiddenPathAt(i);
            file.before = diskText(file.path);
            if (editor->isDirty() && editor->documentText(file.after))
            {
                files.push_back(std::move(file));
            }
        }
        if (files.empty() || context_ == nullptr)
        {
            return;
        }
        ClassEditReviewDialog dialog;
        dialog.setFiles(stripText(), std::move(files));
        dialog.showModal(context_->frame);
        if (!dialog.chosen().empty())
        {
            open(dialog.chosen());   // the hidden buffer becomes the tab's document
        }
    }

    bool DocumentsController::settleHiddenBuffers()
    {
        const bool settled = tabs_->settleHidden([this]() { return saveHiddenBuffers(); });
        refreshStrip();
        return settled;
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
        std::string note;
        const bool saved = write(*editor, path, note);
        if (saved)
        {
            unnamed_.erase(std::remove(unnamed_.begin(), unnamed_.end(), old), unnamed_.end());
        }
        tabs_->editorSaved(editor);
        if (context_ != nullptr && context_->status)
        {
            context_->status((saved ? "Saved " : "Couldn't save ") + newui::wideToUtf8(path) + (note.empty() ? "" : " (" + note + ")"));
        }
        if (saved)
        {
            onSaved(*this, newui::wideToUtf8(path));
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
