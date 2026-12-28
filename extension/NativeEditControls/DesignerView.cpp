#include "DesignerView.h"

#include <lex/json5_edit.h>
#include "WorkspaceInfo.h"
#include "ComponentEditor.h"
#include "DesignerClipboard.h"
#include "NewControllerDialog.h"
#include "DetachedItemKeeper.h"
#include "IssuesPopup.h"
#include "Logging.h"
#include "TextEncoding.h"

#include <newui/menus.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/rootviewproxy.h>
#include <newui/runloop.h>
#include <newui/cursor.h>
#include <newui/layout.h>
#include <newui/uicolormanager.h>
#include <newui/bundle.h>
#include <newui/dialogs.h>
#include <newui/dragndrop.h>
#include <newui/frame.h>
#include <newui/viewbuilder.h>
// json5's writer uses std::numeric_limits<>::max(), which the windows.h min/max macros break.
#pragma push_macro("min")
#pragma push_macro("max")
#undef min
#undef max
#include <newui/reflection.h>
#include <newui/reflectionio.h>
#include <newui/componentproxy.h>
#include <newui/rootcontroller.h>
#pragma pop_macro("max")
#pragma pop_macro("min")
#include <newui/keyboard_constants.h>
#include <newui/win32/nativehandles.h>
#include <newui/utils.h>

#include <cpptools/compileflags.h>
#include <cpptools_codegen/controllerwiring.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>
#include <utility>

namespace CodeToolsVsix
{
    namespace
    {
        // What a Delegates row can wire: a control in the design, or a tray controller/model.
        newui::Component* wirableOwner(newui::Component* owner)
        {
            if (owner == nullptr) {
                return nullptr;
            }
            if (dynamic_cast<newui::SubView*>(owner) != nullptr || ComponentTray::isTrayComponent(*owner)) {
                return owner;
            }
            return nullptr;
        }
    }

    namespace
    {
        // Mirrors View::hitTestChildren()'s own recursive logic (view.cpp) exactly, but skips
        // exclude (and never recurses into its subtree at all) - needed because hitTestChildren()
        // itself has no such concept, and a FreePosition drag's cursor is *always* inside the
        // dragged view's own live-tracked bounds (a geometric invariant: the cursor's offset
        // within it never changes once grabbed), so an ordinary hit-test re-hits the thing being
        // dragged before it ever reaches whatever real container is actually underneath/around it -
        // a real, reported bug once a dragged view's own parent is rootViewProxy() itself (the
        // dragged view becomes rootViewProxy()'s own frontmost child, permanently self-occluding
        // every nested sibling container).
        newui::SubView* hitTestExcluding(const newui::View& container, const newui::Point& localPt, newui::SubView* exclude)
        {
            newui::Point contentPt(localPt.x + container.origin().x, localPt.y + container.origin().y);
            const std::vector<newui::SubView*>& children = container.childViews();
            for (auto it = children.rbegin(); it != children.rend(); ++it) {
                newui::SubView* child = *it;
                if (child == exclude || !child->isVisible()) {
                    continue;
                }
                const newui::Rect& bounds = child->bounds();
                if (!bounds.contains(contentPt)) {
                    continue;
                }
                newui::Point childLocalPt(contentPt.x - bounds.left(), contentPt.y - bounds.top());
                if (newui::SubView* deeper = hitTestExcluding(*child, childLocalPt, exclude)) {
                    return deeper;
                }
                return child;
            }
            return nullptr;
        }

        // filePath is never assumed to be null-terminated (see
        // NativeEditor.h) - same convention CppEditor.cpp's own copyPath()
        // uses.
        std::wstring copyPath(const wchar_t* filePath, std::size_t filePathLength)
        {
            if (!filePath || filePathLength == 0)
            {
                return std::wstring();
            }
            return std::wstring(filePath, filePathLength);
        }

        // Which shape a document's text is in - see DocumentShape (DesignerView.h). Frame if it has
        // a "rootView" object; Fragment if it is instead a single root object naming a View class
        // (a panel/popup/overlay saved with Bundle::writeView()).
        bool detectShape(const std::string& text, DocumentShape& shape, std::string* error)
        {
            auto fail = [error](const char* message) {
                if (error != nullptr) {
                    *error = message;
                }
                return false;
            };
            if (text.empty()) {
                return fail("the document is empty");
            }
            json5::document doc;
            if (json5::error parseError = json5::from_string(text, doc)) {
                if (error != nullptr) {
                    *error = json5::to_string(parseError);
                }
                return false;
            }
            if (!doc.is_object()) {
                return fail("the document is not an object");
            }
            bool hasType = false;
            for (const auto& [key, value] : json5::object_view(doc)) {
                const std::string name(key);
                if (name == "rootView" && value.is_object()) {
                    shape = DocumentShape::Frame;
                    return true;
                }
                if (name == "type" && value.is_string()) {
                    hasType = true;
                }
            }
            if (!hasType) {
                return fail("the document has neither a rootView object nor a root view type");
            }
            shape = DocumentShape::Fragment;
            return true;
        }

        // Positions a freshly loaded fragment on the canvas and returns the canvas size it needs (empty
        // if the fragment has no size at all, so the default canvas is kept). A fragment usually has a
        // fixed desiredSize and no saved bounds.
        newui::Size placeFragmentOnCanvas(newui::SubView& fragment)
        {
            newui::Size size = fragment.bounds().size();
            if (size.width <= 0.0f || size.height <= 0.0f) {
                size = fragment.desiredSize();
            }
            if (size.width <= 0.0f || size.height <= 0.0f) {
                return newui::Size();
            }
            fragment.setBounds(newui::Rect(DesignerView::kFragmentCanvasMargin, DesignerView::kFragmentCanvasMargin, size.width, size.height));
            return newui::Size(size.width + 2.0f * DesignerView::kFragmentCanvasMargin, size.height + 2.0f * DesignerView::kFragmentCanvasMargin);
        }

        // A Fragment document's file text: the one root view, exactly as Bundle::writeView() writes it -
        // except its position is written as (0,0): where a program puts it is up to that program, and the
        // canvas margin above is only a design-time convenience.
        std::string fragmentText(newui::SubView& view)
        {
            const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(view));
            if (clazz == nullptr) {
                return std::string();
            }
            const newui::Rect placed = view.bounds();
            view.setBounds(newui::Rect(0.0f, 0.0f, placed.size().width, placed.size().height));
            newui::reflection::ObjectWriter writer;
            writer.setDesignMode(true);
            clazz->write(&view, &writer, std::string());
            view.setBounds(placed);
            return json5::to_string(writer.doc);
        }

        std::string readTextFile(const std::string& utf8Path)
        {
            std::ifstream in(utf8ToWide(utf8Path), std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        }

        // The real newui::Dialog::showOpenFile()/showSaveFile() (native
        // IFileDialog, dialogs.h) - not a raw GetOpenFileNameW()/
        // GetSaveFileNameW() call, which would've duplicated a real,
        // already-built mechanism. Filtered to *.newui specifically,
        // since load()/save() only ever accept a real "<root>\Resources\
        // <bundleName>.newui" path anyway (resolveBundleNameAndRoot()
        // above). Backs the toolbar's own Open/Save buttons - see their
        // own header comment (Workspace.h) for why those are only a
        // temporary testing-phase convenience. Returns an empty string
        // if the user cancels or the dialog couldn't be shown.
        std::wstring showNewuiFileDialog(HWND hwndOwner, bool forSave)
        {
            newui::FileDialogOptions options;
            options.title = forSave ? "Save Designer Document" : "Open Designer Document";
            options.defaultExtension = "newui";
            options.filters.push_back({"newui files", "*.newui"});

            std::string utf8Path;
            bool ok = forSave ? newui::Dialog::showSaveFile(hwndOwner, options, utf8Path)
                               : newui::Dialog::showOpenFile(hwndOwner, options, utf8Path);
            return ok ? utf8ToWide(utf8Path) : std::wstring();
        }
    }

    struct DesignerView::VerifyState
    {
        std::atomic<bool> alive{true};
        std::atomic<unsigned> generation{0};
    };

    DesignerView* DesignerView::create(newui::RootView& root, newui::SubView* contentHost, bool ownBar)
    {
        auto* view = root.createOwned<DesignerView>();
        if (view == nullptr) {
            return nullptr;
        }
        newui::View* host = contentHost != nullptr ? static_cast<newui::View*>(contentHost) : static_cast<newui::View*>(&root);
        auto hostLayout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
        hostLayout->setSpacing(0.0f);
        hostLayout->setPadding(0.0f);
        host->setLayout(std::move(hostLayout));
        view->setName("designerView");
        view->setVisible(true);
        view->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        host->addChild(view);
        view->setupUI(root, ownBar);
        return view;
    }

    void DesignerView::beforeDestruction()
    {
        if (verifyState_ != nullptr) {
            verifyState_->alive = false;   // a worker still running drops its result
        }
        if (newui::RunLoop::current()) {
            newui::RunLoop::current().cancelPosts(this);
        }
        // Drops the steps while the tree is whole: their keepers free what is detached.
        undoStack_.clear();
        // The root keeps the overlay, which reads viewDesignerController_.
        if (newui::RootView* root = rootView()) {
            root->setOverlay(nullptr);
        }
        newui::SubView::beforeDestruction();
    }

    newui::SyncReturn DesignerView::handleThemeChanged(ThemeEvents&)
    {
        if (newui::RootView* root = rootView()) {
            root->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::WindowBackground));
            if (workspace_ != nullptr) workspace_->applyTheme();
            root->refreshThemes();   // reopens the uxtheme handles the themed styles hold
            root->redraw();
        }
        return newui::SyncReturn::Ignored;
    }

    void DesignerView::notifyStateChanged()
    {
        if (!isDestroying()) {
            onStateChanged(*this);
        }
    }

    bool DesignerView::setupUI(newui::RootView& rootRef, bool ownBar)
    {
        newui::RootView* root = &rootRef;
        viewDesignerController_ = createOwned<ViewDesignerController>();
        documentController_ = createOwned<newui::DocumentController>();
        connect(ThemeEvents::instance().onChanged, [this](ThemeEvents& events) { return handleThemeChanged(events); });
        document_ = new DesignerDocument();
        documentController_->addDocument(document_);  // takes ownership
        connect(document_->onReadFile, [this](DesignerDocument&, const std::string& path, bool& ok) {
            ok = loadFromFile(path);
            return newui::SyncReturn::Handled;
        });
        connect(document_->onWriteFile, [this](DesignerDocument&, const std::string& path, bool& ok) {
            ok = saveToFile(path);
            return newui::SyncReturn::Handled;
        });
        connect(document_->onModifiedChanged, [this](newui::Document&) {
            notifyStateChanged();
            return newui::SyncReturn::Handled;
        });

        root->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::WindowBackground));

        // The Workspace fills this view; root itself is never the edited document (load()/save() work against
        // workspace_->rootViewProxy()), and root-level concerns below (overlay, global mouse/key hooks) target root.
        auto ownLayout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
        ownLayout->setSpacing(0.0f);
        ownLayout->setPadding(0.0f);
        setLayout(std::move(ownLayout));

        workspace_ = new Workspace(ownBar);
        workspace_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(workspace_);

        // Selection + handles (designer-plan.md 6.1 item 3) - root owns the
        // overlay (Overlay isn't a SubView, see overlay.h), painted last on
        // top of the whole pane every repaint. root->onMouseDown fires
        // unconditionally for every mouse down anywhere in the pane (unlike
        // a hit-tested child's own onMouseDown - RootView::mouseDown(),
        // rootview.cpp), which is what lets handleMouseDownForSelection()
        // below check "is this click inside the design surface at all"
        // before hit-testing into it - a handler attached to rootViewProxy_
        // itself would never fire for a click that lands on one of its own
        // children instead (hitTestChildren() always dispatches to the
        // deepest hit target, not its ancestors).
        // workspace_->canvasWell(), not rootViewProxy()/frameProxy() - a
        // real, caught mistake: frameProxy_ is a *fixed* kDefaultCanvasWidth/
        // Height (640x460) rect, centered inside canvasWell_ (the actual
        // Splitter-constrained viewport pane - see Workspace.cpp's own
        // "canvasWell_ is the one that grows/shrinks" comment). Clipping to
        // frameProxy_/rootViewProxy_'s own bounds does nothing once the
        // window is narrow enough that the fixed 640px canvas genuinely
        // extends past canvasWell_'s own right edge, into the same screen
        // region the Properties pane occupies - canvasWell_ itself is the
        // one view guaranteed never to overlap the Toolbox/Properties
        // panes either way, so it's the right clip target regardless of
        // how frameProxy_'s own fixed size compares to it.
        auto selectionOverlay = std::make_unique<SelectionOverlay>(*viewDesignerController_, workspace_->canvasWell());
        selectionOverlay_ = selectionOverlay.get();
        selectionOverlay_->setActiveDragCuesProvider([this]() { return activeMoveDragCues(); });
        selectionOverlay_->setReparentTargetProvider([this]() { return reparentTargets(); });
        selectionOverlay_->setDropGhostProvider([this]() { return toolboxHoverGhostRect(); });
        root->setOverlay(std::move(selectionOverlay));
        // The handles and tags belong to the canvas; another surface covers it, so they go too.
        connect(workspace_->onSurfaceChanged, [this](Workspace&) {
            selectionOverlay_->setVisible(designerSurfaceShown());
            if (newui::RootView* shown = rootView()) shown->redraw();
            notifyStateChanged();
            return newui::SyncReturn::Handled;
        });
        connect(root->onMouseDown, [this](auto&&... a) { return handleMouseDownForSelection(std::forward<decltype(a)>(a)...); });
        connect(root->onMouseMove, [this](auto&&... a) { return handleMouseMove(std::forward<decltype(a)>(a)...); });
        connect(root->onMouseUp, [this](auto&&... a) { return handleMouseUp(std::forward<decltype(a)>(a)...); });
        connect(root->onMouseDblClick, [this](auto&&... a) { return handleMouseDblClick(std::forward<decltype(a)>(a)...); });

        // root->onKeyDown fires for EVERY key (RootView::keyEvent() calls it first, then also
        // hands the key to focusedSubView_), so handleKeyDown() itself checks
        // canvasOwnsKeyboard() - see it for why "nothing focused" means the canvas.
        connect(root->onKeyDown, [this](auto&&... a) { return handleKeyDown(std::forward<decltype(a)>(a)...); });

        // PropertiesGrid and Document Outline both learn about selection
        // changes this way - through ViewDesignerController's own
        // notification, not because this class knows they exist.
        connect(viewDesignerController_->onSelectionChanged, [this](auto&&... a) { return handleSelectionChanged(std::forward<decltype(a)>(a)...); });

        // viewDesignerModel_ is the real Model behind both
        // viewDesignerController_ (Controller::setModel(), previously
        // left unpointed - see ViewDesignerModel.h's own header comment)
        // and Document Outline's own DocumentOutlineModel adapter - wired
        // to workspace_->rootViewProxy() once, here, since that pointer's
        // identity never changes for this editor's lifetime (only its
        // children do, over time - see refresh()'s own call sites below
        // and in load()).
        viewDesignerModel_ = new ViewDesignerModel();
        viewDesignerController_->setModel(viewDesignerModel_);   // the controller owns it
        viewDesignerModel_->setRoot(workspace_->rootViewProxy());
        workspace_->documentOutlinePane()->setViewDesignerModel(viewDesignerModel_);
        connect(workspace_->documentOutlinePane()->onSelectionActivated, [this](auto&&... a) { return handleOutlineSelectionActivated(std::forward<decltype(a)>(a)...); });
        connect(workspace_->documentOutlinePane()->onComponentActivated, [this](DocumentOutline&, newui::Component* component) {
            selectComponent(component);
            return newui::SyncReturn::Handled;
        });
        connect(workspace_->documentOutlinePane()->onDropRequested, [this](auto&&... a) { return handleOutlineDropRequested(std::forward<decltype(a)>(a)...); });
        connect(workspace_->onDesignSurfaceChanged, [this](auto&&... a) { return handleDesignSurfaceChanged(std::forward<decltype(a)>(a)...); });
		connect(viewDesignerModel_->onChanged, [this](auto&&... a) { return handleViewDesignerModelChanged(std::forward<decltype(a)>(a)...); });

        // The document's own settings: its title is the mock frame's, and Properties edits it with nothing selected.
        DocumentSettings::registerReflection();
        documentSettings_ = createOwned<DocumentSettings>();
        connect(documentSettings_->onChanged, [this](newui::Model&) {
            workspace_->frameProxy()->setTitle(documentSettings_->title());
            refreshSourceIfUnedited();
            rootView()->markDirty();
            return newui::SyncReturn::Handled;
        });

        // The component tray shows what the document's root owns; the Toolbox's controllers and models land there.
        workspace_->componentTray()->setRoot(workspace_->rootViewProxy());
        connect(workspace_->componentTray()->onComponentClicked, [this](ComponentTray&, newui::Component* component) {
            selectComponent(component);
            return newui::SyncReturn::Handled;
        });
        connect(workspace_->componentTray()->onRenameRequested,
            [this](ComponentTray&, newui::Component* component, const std::string& name) {
                renameComponent(component, name);
                return newui::SyncReturn::Handled;
            });
        connect(workspace_->toolboxPane()->onComponentEntryActivated, [this](Toolbox&, newui::Component* component) {
            addComponent(component);
            return newui::SyncReturn::Handled;
        });


        // A drop target on the design surface's root: COMDropTarget's hit-test walks up from
        // whichever View is under the cursor, so this catches a drop anywhere over the document,
        // however deeply nested the control underneath.
        auto surfaceDropTarget = std::make_unique<newui::DropTarget>();
        connect(surfaceDropTarget->onTextDragOver, [this](auto&&... a) { return handleTextDragOver(std::forward<decltype(a)>(a)...); });
        connect(surfaceDropTarget->onDragLeave, [this](auto&&... a) { return handleDragLeave(std::forward<decltype(a)>(a)...); });
        connect(surfaceDropTarget->onTextDroppedAt, [this](auto&&... a) { return handleTextDroppedAt(std::forward<decltype(a)>(a)...); });
        workspace_->rootViewProxy()->setDropTarget(std::move(surfaceDropTarget));

        // undoStack_ backs PropertiesGrid's own undo-aware property
        // commits, Workspace's own Toolbox-add wiring, this class's own
        // Delete handling below, and the toolbar's Undo/Redo buttons -
        // onActionPushed keeps their enabled state honest after any of
        // those, not just after an undo()/redo() click.
        workspace_->propertiesPane()->setUndoStack(&undoStack_);
        // PropertiesModel::Kind::ParentPicker's own candidate list/commit path - see
        // parentCandidatesFor()/handlePropertiesParentChangeRequested()'s own comments.
        PropertiesGrid* grid = workspace_->propertiesPane();
        connect(grid->onParentCandidates, [this](PropertiesGrid&, newui::SubView* view, PropertiesGrid::ParentCandidates& out) {
            out = parentCandidatesFor(view);
            return newui::SyncReturn::Handled;
        });
        connect(grid->onParentChangeRequested, [this](PropertiesGrid&, newui::SubView* view, newui::SubView* newParent) {
            handlePropertiesParentChangeRequested(view, newParent);
            return newui::SyncReturn::Handled;
        });
        connect(grid->onComponentCandidates, [this](PropertiesGrid&, newui::Component* owner,
                                                    const newui::reflection::Property* property,
                                                    PropertiesGrid::ComponentCandidates& out) {
            out = componentCandidatesFor(owner, property);
            return newui::SyncReturn::Handled;
        });
        connect(grid->onComponentChangeRequested, [this](PropertiesGrid&, newui::Component* owner,
                                                         const newui::reflection::Property* property,
                                                         newui::Component* target) {
            changeComponent(owner, property, target);
            return newui::SyncReturn::Handled;
        });
        workspace_->setUndoStack(&undoStack_);

        // The Delegates rows: each recorded handler with what its last check found, and a hint when
        // there is nothing yet; a double-click adds a handler (activateDelegate()).
        {
            PropertiesModel::DelegatePresenter presenter;
            presenter.status = [this](newui::Component* owner, const std::string& delegateName,
                                      const std::string& descriptor) -> std::optional<cpptools::BindingCheck> {
                const auto* view = dynamic_cast<const newui::SubView*>(owner);
                if (view == nullptr) {
                    return std::nullopt;
                }
                for (const VerifiedBinding& binding : bindingChecks_) {
                    if (binding.viewName == view->name() && binding.delegate == delegateName &&
                        binding.descriptor == descriptor) {
                        return binding.check;
                    }
                }
                return std::nullopt;
            };
            presenter.emptyText = [this]() -> std::string {
                const bool canWire = document_ != nullptr && document_->hasFilePath() && shape_ == DocumentShape::Frame;
                return canWire ? "(double-click to add a handler)" : std::string();
            };
            presenter.controllerName = [this]() -> std::string {
                const std::optional<ControllerRef> controller = controllerRef();
                return controller ? controller->name : std::string();
            };
            workspace_->propertiesPane()->model().setDelegatePresenter(std::move(presenter));
            connect(grid->onDelegateActivated,
                [this](PropertiesGrid&, newui::Component* owner, const std::string& delegateName, const std::vector<std::string>& recorded) {
                    if (newui::Component* view = wirableOwner(owner)) {
                        activateDelegate(*view, delegateName, recorded);
                    }
                    return newui::SyncReturn::Handled;
                });
            connect(grid->onDelegateHint, [this](PropertiesGrid&, const std::string& message) {
                setDelegateStatusMessage(message);
                return newui::SyncReturn::Handled;
            });
            connect(grid->onDelegateDefaultName,
                [](PropertiesGrid&, newui::Component* owner, const std::string& delegateName, std::string& name) {
                    if (newui::Component* view = wirableOwner(owner)) {
                        name = defaultHandlerNameFor(*view, delegateName);
                    }
                    return newui::SyncReturn::Handled;
                });
            connect(grid->onDelegateWire,
                [this](PropertiesGrid&, newui::Component* owner, const std::string& delegateName, const std::string& handlerName) {
                    if (newui::Component* view = wirableOwner(owner)) {
                        wireDelegateAs(*view, delegateName, handlerName);
                    }
                    return newui::SyncReturn::Handled;
                });
            connect(grid->onDelegateReuseCandidates,
                [this](PropertiesGrid&, newui::Component* owner, const std::string& delegateName, std::vector<std::string>& names) {
                    if (newui::Component* view = wirableOwner(owner)) {
                        names = reusableHandlers(*view, delegateName);
                    }
                    return newui::SyncReturn::Handled;
                });
            connect(grid->onDelegateReuse,
                [this](PropertiesGrid&, newui::Component* owner, const std::string& delegateName, const std::string& handlerName) {
                    if (newui::Component* view = wirableOwner(owner)) {
                        wireDelegateAs(*view, delegateName, handlerName, /*reuseExisting=*/true);
                    }
                    return newui::SyncReturn::Handled;
                });
            connect(grid->onDelegateJump,
                [this](PropertiesGrid&, newui::Component*, const std::string&, const std::string& descriptor) {
                    openHandlerSource(descriptor);
                    return newui::SyncReturn::Handled;
                });
            connect(grid->onDelegateRemove,
                [this](PropertiesGrid&, newui::Component* owner, const std::string& delegateName, const std::string& descriptor) {
                    if (newui::Component* view = wirableOwner(owner)) {
                        unwireDelegate(*view, delegateName, descriptor);
                    }
                    return newui::SyncReturn::Handled;
                });
            connect(onBindingsVerified, [this](DesignerView&) {
                refreshDelegateRows();
                return newui::SyncReturn::Handled;
            });
            connect(workspace_->issuesLabel()->onMouseDown,
                [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
                    showControllerIssues();
                    return newui::SyncReturn::Handled;
                });
        }

        // A layer over the canvas well, which owns it.
        menuDesigner_ = workspace_->canvasWell()->createOwned<MenuDesigner>();
        workspace_->canvasWell()->addChild(menuDesigner_);
        menuDesigner_->setUndoStack(&undoStack_);
        connect(menuDesigner_->onSelectionChanged, [this](MenuDesigner&, newui::MenuItem* item) {
            handleMenuItemSelected(item);
            return newui::SyncReturn::Handled;
        });
        connect(menuDesigner_->onChanged, [this](MenuDesigner&) {
            markDirty();
            workspace_->propertiesPane()->treeView()->style().markDirty();
            rootView()->markDirty();
            return newui::SyncReturn::Handled;
        });
        connect(workspace_->canvasWell()->onSizeChanged, [this](auto&&... a) { return handleCanvasWellSizeChanged(std::forward<decltype(a)>(a)...); });
        // A menu item's text is its bar button's label.
        // An undo can run while another bar (or none) is open: relabel the edited item's own bar.
        connect(workspace_->propertiesPane()->onAfterCommit, [this](PropertiesGrid&, newui::Component* edited) {
            if (auto* item = dynamic_cast<newui::MenuItem*>(edited)) {
                if (newui::MenuBar* bar = menuBarOf(item)) {
                    bar->rebuildButtons();
                }
            }
            if (edited != nullptr && ComponentTray::isTrayComponent(*edited)) {
                viewDesignerModel_->refresh();   // a renamed chip / outline row
            }
            menuDesigner_->refresh();
            refreshSourceIfUnedited();
            return newui::SyncReturn::Handled;
        });
        connect(workspace_->onPrimarySelection, [this](Workspace&, newui::SubView*& selected) {
            selected = viewDesignerController_->primary();
            return newui::SyncReturn::Handled;
        });
        connect(undoStack_.onActionPushed, [this](auto&&... a) { return handleUndoStackActionPushed(std::forward<decltype(a)>(a)...); });
        connect(workspace_->sourceView()->textControl()->model().onHistoryChanged, [this](auto&&... a) { return handleSourceHistoryChanged(std::forward<decltype(a)>(a)...); });

        // New/Open/Save/Undo/Redo - temporary testing-phase convenience,
        // see workspace_->newButton() etc.'s own header comment
        // (Workspace.h) for why. Control::onClick, inherited by
        // ToolbarButton - not a ToolbarButton-specific delegate.
        if (ownBar) {
            connect(workspace_->modeControl()->onSelectionChanged, [this](auto&&... a) { return handleModeChanged(std::forward<decltype(a)>(a)...); });
            connect(workspace_->newButton()->onClick, [this](auto&&... a) { return handleNewClicked(std::forward<decltype(a)>(a)...); });
            connect(workspace_->openButton()->onClick, [this](auto&&... a) { return handleOpenClicked(std::forward<decltype(a)>(a)...); });
            connect(workspace_->saveButton()->onClick, [this](auto&&... a) { return handleSaveClicked(std::forward<decltype(a)>(a)...); });
            connect(workspace_->undoButton()->onClick, [this](auto&&... a) { return handleUndoClicked(std::forward<decltype(a)>(a)...); });
            connect(workspace_->redoButton()->onClick, [this](auto&&... a) { return handleRedoClicked(std::forward<decltype(a)>(a)...); });
        }

        // View::addChild()/setLayout() (which the ViewBuilder chain above
        // runs through) only ever call updateLayout() - never markDirty()/
        // invalidate() (see RootView::setBounds()'s own comment: only an
        // actual resize, via resizeImageBuffer(), triggers a real repaint
        // synchronously). On a RootView that's already shown (true for
        // this editor's testharness-hosted rootViewOwned_ case, and for
        // any real VS document pane by the time a later Open reaches
        // load() below), nothing else would ever ask Windows to paint the
        // Workspace tree just built - it would just sit correctly laid
        // out but never drawn until some unrelated interaction (e.g.
        // dragging a Splitter, which goes through Control's own hover/
        // press style().markDirty()) happened to touch it.
        root->markDirty();
        return true;
    }

    std::vector<std::unique_ptr<ComponentEditor>> DesignerView::createComponentEditorsFor(newui::SubView* view)
    {
        std::vector<std::unique_ptr<ComponentEditor>> editors;
        if (view == nullptr || view->hasDesignTimeFlag(newui::DesignTimeFlags::Internal)
            || view->hasDesignTimeFlag(newui::DesignTimeFlags::ReadOnly)) {
            return editors;
        }

        const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(*view));
        editors.push_back(ComponentEditorRegistry::instance().createEditor(clazz, view));   // may be null
        if (dynamic_cast<newui::GridLayout*>(view->layout()) != nullptr) {
            editors.push_back(std::make_unique<GridLayoutEditor>(view));
        }

        editors.erase(std::remove_if(editors.begin(), editors.end(),
            [](const std::unique_ptr<ComponentEditor>& e) { return e == nullptr || e->verbCount() == 0; }), editors.end());
        for (auto& editor : editors) {
            editor->setUndoStack(&undoStack_);
            editor->setPostExecuteSync([this] {
                viewDesignerModel_->refresh();
                markDirty();
                rootView()->markDirty();
            });
        }
        return editors;
    }

    std::unique_ptr<ComponentEditor> DesignerView::createComponentEditorFor(newui::SubView* view)
    {
        std::vector<std::unique_ptr<ComponentEditor>> editors = createComponentEditorsFor(view);
        return editors.empty() ? nullptr : std::move(editors.front());
    }

    void DesignerView::editComponent(newui::SubView* view, std::optional<newui::Point> rootPt)
    {
        if (view == nullptr || workspace_ == nullptr || view->hasDesignTimeFlag(newui::DesignTimeFlags::Internal)
            || view->hasDesignTimeFlag(newui::DesignTimeFlags::ReadOnly)) {
            return;
        }

        // Unlike createComponentEditorsFor(), verbless editors count here - only the default
        // property matters.
        std::vector<std::unique_ptr<ComponentEditor>> editors;
        const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(*view));
        editors.push_back(ComponentEditorRegistry::instance().createEditor(clazz, view));
        if (dynamic_cast<newui::GridLayout*>(view->layout()) != nullptr) {
            editors.push_back(std::make_unique<GridLayoutEditor>(view));
        }

        for (auto& editor : editors) {
            if (editor == nullptr || !editor->canEdit()) {
                continue;
            }
            editor->setEditPropertyHandler([this](newui::View* target, const std::vector<std::string>& path) {
                auto* targetView = dynamic_cast<newui::SubView*>(target);
                auto open = [this, targetView, path] {
                    if (workspace_ == nullptr || targetView == nullptr) {
                        return;
                    }
                    if (workspace_->propertiesPane()->selected() != targetView) {
                        viewDesignerController_->selectExclusive(targetView);
                        rootView()->markDirty();
                    }
                    workspace_->propertiesPane()->editProperty(path);
                };
                if (newui::RunLoop::current()) {
                    newui::RunLoop::current().post(this, std::move(open));
                } else {
                    open();
                }
            });
            if (rootPt.has_value()) {
                editor->editAt(*rootPt);
            } else {
                editor->edit();
            }
            rootView()->markDirty();
            return;
        }
    }

    void DesignerView::showComponentContextMenu(newui::SubView* view, const newui::Point& rootLocalPt)
    {
        HWND hwnd = newui::win32::toHWND(rootView()->windowHandle());
        if (view == nullptr || hwnd == nullptr) {
            return;
        }
        std::vector<std::unique_ptr<ComponentEditor>> editors = createComponentEditorsFor(view);   // may be empty

        newui::MenuItem menu;
        // Every item's action runs inside ContextMenu::show() (dispatchCommand() fires onClick before
        // it returns), so editor, this local menu and the captured `this` are all still alive.
        auto add = [](newui::MenuItem& parent, const std::string& text, std::function<void()> action,
                       bool enabled = true, const std::string& shortcut = std::string()) {
            newui::MenuItem* item = parent.addChild(new newui::MenuItem(text));
            item->state().setEnabled(enabled);
            item->setShortcutText(shortcut);
            item->onClick.add([action](newui::MenuItem&) {
                action();
                return newui::SyncReturn::Handled;
            });
            return item;
        };

        // A disabled title row - which control this menu is for - then a separator.
        std::string title = view->name();
        if (title.empty()) {
            const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(*view));
            title = clazz != nullptr ? clazz->name() : std::string("(unnamed)");
        }
        add(menu, title, [] {}, false);
        menu.addChild(newui::MenuItem::Separator());

        for (auto& editor : editors) {
            ComponentEditor* rawEditor = editor.get();
            for (std::size_t i = 0; i < rawEditor->verbCount(); ++i) {
                add(menu, rawEditor->verb(i), [rawEditor, i] { rawEditor->executeVerb(i); });
            }
            menu.addChild(newui::MenuItem::Separator());
        }

        const bool canPaste = !DesignerClipboard::readClipboard().empty();
        add(menu, "Cut", [this] { cutSelection(); }, true, "Ctrl+X");
        add(menu, "Copy", [this] { copySelection(); }, true, "Ctrl+C");
        add(menu, "Paste", [this] { pasteFromClipboard(); }, canPaste, "Ctrl+V");
        add(menu, "Duplicate", [this] { duplicateSelection(); }, true, "Ctrl+D");
        add(menu, "Delete", [this] { deleteSelection(); }, true, "Del");
        menu.addChild(newui::MenuItem::Separator());

        newui::MenuItem* order = add(menu, "Order", [] {});
        add(*order, "Bring to Front", [this] { reorderSelection(ZOrderOp::BringToFront); }, true, "Ctrl+Shift+PgUp");
        add(*order, "Send to Back", [this] { reorderSelection(ZOrderOp::SendToBack); }, true, "Ctrl+Shift+PgDn");
        add(*order, "Bring Forward", [this] { reorderSelection(ZOrderOp::BringForward); }, true, "Ctrl+PgUp");
        add(*order, "Send Backward", [this] { reorderSelection(ZOrderOp::SendBackward); }, true, "Ctrl+PgDn");

        newui::MenuItem* align = add(menu, "Align", [] {}, canArrange(2));
        add(*align, "Left", [this] { alignSelection(AlignKind::Left); });
        add(*align, "Center", [this] { alignSelection(AlignKind::HorizontalCenter); });
        add(*align, "Right", [this] { alignSelection(AlignKind::Right); });
        add(*align, "Top", [this] { alignSelection(AlignKind::Top); });
        add(*align, "Middle", [this] { alignSelection(AlignKind::VerticalMiddle); });
        add(*align, "Bottom", [this] { alignSelection(AlignKind::Bottom); });
        newui::MenuItem* space = add(menu, "Space Evenly", [] {}, canArrange(3));
        add(*space, "Horizontally", [this] { distributeSelection(DistributeKind::Horizontal); });
        add(*space, "Vertically", [this] { distributeSelection(DistributeKind::Vertical); });
        newui::MenuItem* size = add(menu, "Make Same Size", [] {}, canArrange(2));
        add(*size, "Width", [this] { matchSizeSelection(MatchSizeKind::Width); });
        add(*size, "Height", [this] { matchSizeSelection(MatchSizeKind::Height); });
        add(*size, "Both", [this] { matchSizeSelection(MatchSizeKind::Both); });
        if (!onAskClaude.empty()) {
            menu.addChild(newui::MenuItem::Separator());
            add(menu, "Ask Claude", [this] { onAskClaude(*this, selectionText()); });
        }

        POINT screenPt = { static_cast<LONG>(rootLocalPt.x), static_cast<LONG>(rootLocalPt.y) };
        ::ClientToScreen(hwnd, &screenPt);
        newui::ContextMenu contextMenu;
        contextMenu.show(hwnd, menu, screenPt.x, screenPt.y);
    }

    bool DesignerView::hitTestDesignSurface(const newui::Point& pt, newui::SubView*& target) const
    {
        target = nullptr;
        CanvasWell* canvasWell = workspace_ ? workspace_->canvasWell() : nullptr;
        newui::Rect canvasWellBounds = canvasWell != nullptr ? SelectionOverlay::boundsInRootView(canvasWell) : newui::Rect();

        // Gate on canvasWellBounds first, before ever consulting
        // rootViewProxy()'s own bounds below - a real, reported bug
        // otherwise (same root cause SelectionOverlay's own clipView_ was
        // added to fix): frameProxy_ is a *fixed* 640x460 rect that can
        // extend past canvasWell's own edge into the Toolbox/Properties
        // panes' screen region once the window is narrow enough, so a
        // click on e.g. a Properties row's own expand arrow could still
        // satisfy surfaceBounds.contains(pt) below and silently change the
        // canvas selection underneath it. canvasWell is the one view
        // guaranteed never to overlap those panes, so nothing outside it
        // can possibly be a real click on the design surface.
        if (canvasWell == nullptr || !canvasWellBounds.contains(pt)) {
            return false;
        }

        newui::RootViewProxy* surface = workspace_ ? workspace_->rootViewProxy() : nullptr;
        if (surface == nullptr || !surface->isVisible()) {
            return false;
        }

        // pt is already root-local (same space RootView::mouseDown() passes
        // to onMouseDown), matching what boundsInRootView() computes - the
        // canvasWellBounds gate above already excluded anything outside
        // the visible canvas viewport; this one still matters on its own
        // terms too (frameProxy_'s fixed size can leave real empty margin
        // *inside* canvasWell around a smaller/centered canvas).
        newui::Rect surfaceBounds = SelectionOverlay::boundsInRootView(surface);
        if (!surfaceBounds.contains(pt)) {
            return false;
        }

        newui::Point localPt(pt.x - surfaceBounds.left(), pt.y - surfaceBounds.top());
        newui::Point unused;
        target = surface->hitTestChildren(localPt, unused);
        // Clicking a part that can't be selected (a tab button, a slider's thumb) selects the
        // nearest selectable ancestor instead.
        while (target != nullptr && !target->isSelectableAtDesignTime()) {
            target = dynamic_cast<newui::SubView*>(target->parent());
        }
        return true;
    }

    newui::SyncReturn DesignerView::handleMouseDblClick(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t btnMask, std::uint32_t /*keyMask*/)
    {
        if (sourceMode_ || !designerSurfaceShown()) {
            return newui::SyncReturn::Ignored;   // the canvas is hidden - its area belongs to the Source text or another surface
        }
        newui::SubView* target = nullptr;
        if ((btnMask & newui::mbmLeftButton) == 0 || !hitTestDesignSurface(pt, target) || target == nullptr) {
            return newui::SyncReturn::Ignored;
        }
        // The double-click's first click already selected target (handleMouseDownForSelection()).
        viewDesignerController_->selectExclusive(target);

        // On a MenuBar's button: rename that menu in place. Posted - RootView resets focus after
        // this handler, which would end the edit before it starts.
        auto* bar = dynamic_cast<newui::MenuBar*>(target);
        newui::MenuItem* menu = bar != nullptr ? menuDesigner_->topLevelMenuAt(pt) : nullptr;
        if (menu != nullptr) {
            const auto& menus = bar->menus();
            const std::size_t index = static_cast<std::size_t>(std::find(menus.begin(), menus.end(), menu) - menus.begin());
            auto rename = [this, bar, index] {
                if (menuDesigner_->menuBar() == bar) {
                    menuDesigner_->beginEdit(&bar->root(), index);
                }
            };
            if (newui::RunLoop::current()) {
                newui::RunLoop::current().post(this, std::move(rename));
            } else {
                rename();
            }
            return newui::SyncReturn::Handled;
        }
        editComponent(target, pt);
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn DesignerView::handleMouseDownForSelection(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t btnMask, std::uint32_t keyMask)
    {
        if (sourceMode_ || !designerSurfaceShown()) {
            return newui::SyncReturn::Ignored;   // the canvas is hidden - its area belongs to the Source text or another surface
        }
        // A click on the menu designer's own columns belongs to them, not the canvas.
        if (menuDesigner_ != nullptr && menuDesigner_->contains(pt)) {
            moveDragEntries_.clear();
            moveDragStarted_ = false;
            return newui::SyncReturn::Ignored;
        }

        // Checked first, so grabbing a guide line always starts a resize
        // rather than a selection - CanvasWell.h's own class comment has
        // the full reasoning for why this is driven from here rather than
        // CanvasWell's own onMouseDown.
        CanvasWell* canvasWell = workspace_ ? workspace_->canvasWell() : nullptr;
        newui::Rect canvasWellBounds = canvasWell != nullptr ? SelectionOverlay::boundsInRootView(canvasWell) : newui::Rect();
        if (canvasWell != nullptr) {
            newui::Point canvasLocalPt(pt.x - canvasWellBounds.left(), pt.y - canvasWellBounds.top());
            if (canvasWell->beginResizeDrag(canvasLocalPt)) {
                return newui::SyncReturn::Handled;
            }
        }

        newui::SubView* target = nullptr;
        if (!hitTestDesignSurface(pt, target)) {
            return newui::SyncReturn::Ignored;
        }

        // Right-click: select what's under the cursor (unless it's already part of the selection -
        // the menu then applies to it without collapsing a multi-selection), then show its
        // ComponentEditor's verbs. Never arms a move-drag.
        if ((btnMask & newui::mbmRightButton) != 0) {
            // On a MenuBar's button: that menu's item commands.
            newui::MenuItem* menu = nullptr;
            if (dynamic_cast<newui::MenuBar*>(target) != nullptr && menuDesigner_ != nullptr) {
                viewDesignerController_->selectExclusive(target);   // opens the menu designer
                menu = menuDesigner_->topLevelMenuAt(pt);
            }
            if (menu != nullptr) {
                menuDesigner_->select(menu);
                rootView()->markDirty();
                menuDesigner_->showContextMenu(menu, pt);
                return newui::SyncReturn::Handled;
            }
            if (target != nullptr) {
                const std::vector<newui::SubView*> selected = viewDesignerController_->selected();
                if (std::find(selected.begin(), selected.end(), target) == selected.end()) {
                    viewDesignerController_->selectExclusive(target);
                }
                rootView()->markDirty();
                showComponentContextMenu(target, pt);
            }
            return newui::SyncReturn::Handled;
        }

        if ((keyMask & newui::kmCtrl) != 0) {
            viewDesignerController_->toggleSelection(target);
        } else {
            viewDesignerController_->selectExclusive(target);
            // A MenuBar's buttons aren't selectable views - a press on one selects that menu and
            // can drag it (the bar itself moves by its empty area).
            if (dynamic_cast<newui::MenuBar*>(target) != nullptr) {
                newui::MenuItem* menu = menuDesigner_->topLevelMenuAt(pt);
                menuDesigner_->select(menu);
                if (menu != nullptr) {
                    menuDesigner_->armDrag(menu, pt);
                    rootView()->markDirty();
                    endDragCursors();
                    moveDragEntries_.clear();
                    moveDragStarted_ = false;
                    return newui::SyncReturn::Ignored;
                }
            }
        }

        // Same reasoning as setupUI()'s/load()'s own markDirty() calls -
        // nothing else asks Windows to repaint just because the overlay's
        // own selection state changed.
        rootView()->markDirty();

        // Arms a potential move-drag for whatever's selected now (empty if target was null and
        // nothing else was already selected, or if a Ctrl+click just toggled the only selected
        // view off) - handleMouseMove()/handleMouseUp() do nothing with a move-drag at all while
        // moveDragEntries_ is empty. A view with no real parent() (shouldn't happen for anything
        // actually attached to the tree, but real - a freshly-toolbox-created, not-yet-attached
        // instance could theoretically reach here) is skipped rather than captured with a null
        // parent. A view whose parent's real Layout affords no per-child geometry edit at all
        // (policyFor(...).kind() == None - CardLayout, or any future/unrecognized Layout subtype)
        // is skipped too - matching how the real running app behaves, that Layout always computes
        // this view's position; there's no free "wherever you left it" input to drag in the first
        // place, so dragging is refused outright rather than allowed and left to silently disagree
        // with the layout later. AnchorLayout/no-Layout, FlexLayout, and GridLayout parents are
        // all now draggable (previously only AnchorLayout/no-Layout was) - see
        // LayoutEditingPolicy.h's own FreePosition/LinearReorder/GridCell policies.
        endDragCursors();
        moveDragEntries_.clear();
        moveDragStarted_ = false;
        // TEMPORARY diagnostic - remove once the "no move-drag entry armed" investigation is done.
        
        if (target != nullptr) {
            moveDragStartPt_ = pt;
            for (newui::SubView* view : viewDesignerController_->selected()) {
                newui::View* parent = view->parent();
                if (parent == nullptr) {                    
                    continue;
                }
                const LayoutEditingPolicy& policy = policyFor(parent, view);   // a layout-ignored view is free wherever it sits
                if (policy.kind() == GeometryEditKind::None) {
                    
                    continue;
                }
                
                newui::Rect startBounds = view->bounds();
                GeometryDragContext ctx;
                ctx.view = view;
                ctx.parent = parent;
                ctx.startBounds = startBounds;
                ctx.startPt = pt;
                ctx.currentPt = pt;
                GeometryEditResult startResult = policy.resolve(ctx);
                moveDragEntries_.push_back({ view, parent, startBounds, &policy, startResult, startResult, pt });
            }
        }
        return newui::SyncReturn::Ignored;
    }

    GeometryDragContext DesignerView::dragContextFor(const MoveDragEntry& entry, const newui::Point& currentPt) const
    {
        GeometryDragContext ctx;
        ctx.view = entry.view;
        ctx.parent = entry.parent;
        ctx.startBounds = entry.startBounds;
        ctx.startPt = moveDragStartPt_;
        ctx.currentPt = currentPt;
        return ctx;
    }

    std::vector<ActiveGeometryDrag> DesignerView::activeMoveDragCues() const
    {
        std::vector<ActiveGeometryDrag> cues;
        // A Toolbox drag hovering the surface: the target layout's own cue (flex insertion line,
        // grid cell) in the same green a canvas reparent target gets. Free position draws none -
        // the ghost outline (toolboxHoverGhostRect()) covers that.
        if (toolboxHover_.active && toolboxHover_.placement.policy != nullptr) {
            GeometryEditKind kind = toolboxHover_.placement.policy->kind();
            if (kind == GeometryEditKind::LinearReorder || kind == GeometryEditKind::GridCell) {
                ActiveGeometryDrag drag;
                drag.policy = toolboxHover_.placement.policy;
                drag.ctx = toolboxHover_.placement.ctx;
                drag.result = toolboxHover_.placement.result;
                drag.isReparentTargetCue = true;
                cues.push_back(drag);
            }
        }
        if (!moveDragStarted_) {
            return cues;  // a plain click that never crossed the drag threshold has nothing more to show
        }
        cues.reserve(moveDragEntries_.size());
        for (const MoveDragEntry& entry : moveDragEntries_) {
            if (entry.pendingReparentTarget != nullptr) {
                // Poised to reparent into a different container - the ordinary same-parent cue
                // (still resolved against entry.parent) would be misleading now, so it's skipped
                // entirely in favor of the reparent-target box (SelectionOverlay's own
                // reparentTargetProvider_). A LinearReorder target additionally gets a real
                // insertion-line cue here, resolved fresh against the target itself - the same
                // "view isn't actually attached there yet, don't trust its own bounds()" trap
                // buildReparentAction() already has to work around.
                const LayoutEditingPolicy& targetPolicy = policyFor(entry.pendingReparentTarget, entry.view);
                if (targetPolicy.kind() == GeometryEditKind::LinearReorder) {
                    newui::Rect viewRootLocalBounds = currentDraggedRootLocalBounds(entry);
                    newui::Point targetRootLocalOrigin = SelectionOverlay::boundsInRootView(entry.pendingReparentTarget).pos();
                    newui::Rect targetLocalBounds(
                        viewRootLocalBounds.left() - targetRootLocalOrigin.x, viewRootLocalBounds.top() - targetRootLocalOrigin.y,
                        viewRootLocalBounds.size().width, viewRootLocalBounds.size().height);

                    GeometryDragContext targetCtx;
                    targetCtx.view = entry.view;
                    targetCtx.parent = entry.pendingReparentTarget;
                    targetCtx.startBounds = targetLocalBounds;
                    targetCtx.startPt = entry.lastPt;
                    targetCtx.currentPt = entry.lastPt;

                    ActiveGeometryDrag drag;
                    drag.policy = &targetPolicy;
                    drag.ctx = targetCtx;
                    drag.result = targetPolicy.resolve(targetCtx);
                    drag.isReparentTargetCue = true;
                    cues.push_back(drag);
                }
                continue;
            }

            // Still within its own current parent - LinearReorder gets no cue at all here (the
            // real live reflow, siblings physically shifting out of the way, already reads as
            // clear feedback on its own; a real, caught bug otherwise: this branch used to also
            // draw the insertion line for an ordinary same-row reorder - "visually too much"
            // once that line started drawing something real instead of the old highlight box it
            // originally replaced). FreePosition/GridCell still get theirs, unaffected.
            if (entry.policy->kind() == GeometryEditKind::LinearReorder) {
                continue;
            }

            ActiveGeometryDrag drag;
            drag.policy = entry.policy;
            drag.ctx = dragContextFor(entry, entry.lastPt);
            drag.result = entry.lastResult;
            cues.push_back(drag);
        }
        return cues;
    }

    newui::SubView* DesignerView::findReparentTargetAt(const newui::Point& rootLocalPt, newui::SubView* dragged) const
    {
        newui::RootViewProxy* surface = workspace_ ? workspace_->rootViewProxy() : nullptr;
        if (surface == nullptr) {
            return nullptr;
        }
        newui::Rect surfaceBounds = SelectionOverlay::boundsInRootView(surface);
        if (!surfaceBounds.contains(rootLocalPt)) {
            return nullptr;
        }

        newui::Point localPt(rootLocalPt.x - surfaceBounds.left(), rootLocalPt.y - surfaceBounds.top());
        newui::SubView* hit = hitTestExcluding(*surface, localPt, dragged);
        newui::View* start = (hit != nullptr) ? static_cast<newui::View*>(hit) : static_cast<newui::View*>(surface);

        for (newui::View* v = start; v != nullptr; v = v->parent()) {
            if (v == surface) {
                return surface;  // always a valid fallback, regardless of its own container-ness
            }
            if (auto* sub = dynamic_cast<newui::SubView*>(v)) {
                if (ToolboxRegistry::isContainer(sub)) {
                    return sub;
                }
            }
        }
        return surface;
    }

    newui::Rect DesignerView::currentDraggedRootLocalBounds(const MoveDragEntry& entry) const
    {
        newui::Rect oldParentRootLocalBounds = SelectionOverlay::boundsInRootView(entry.parent);
        newui::Point dragDelta = entry.lastPt - moveDragStartPt_;
        return newui::Rect(
            oldParentRootLocalBounds.left() + entry.startBounds.left() + dragDelta.x,
            oldParentRootLocalBounds.top() + entry.startBounds.top() + dragDelta.y,
            entry.startBounds.size().width, entry.startBounds.size().height);
    }

    newui::UndoableAction DesignerView::buildReparentAction(const MoveDragEntry& entry, newui::SubView* target)
    {
        newui::SubView* view = entry.view;
        newui::View* oldParent = entry.parent;
        const LayoutEditingPolicy* oldPolicy = entry.policy;

        newui::Rect viewRootLocalBounds = currentDraggedRootLocalBounds(entry);

        // The view's current on-screen position, converted from root-local into target's own
        // local space - the same "translation only, no scale/rotate anywhere" invariant every
        // other geometry computation in this file already relies on.
        newui::Point targetRootLocalOrigin = SelectionOverlay::boundsInRootView(target).pos();
        newui::Rect targetLocalBounds(
            viewRootLocalBounds.left() - targetRootLocalOrigin.x, viewRootLocalBounds.top() - targetRootLocalOrigin.y,
            viewRootLocalBounds.size().width, viewRootLocalBounds.size().height);

        GeometryDragContext newCtx;
        newCtx.view = view;
        newCtx.parent = target;
        newCtx.startBounds = targetLocalBounds;
        newCtx.startPt = entry.lastPt;
        newCtx.currentPt = entry.lastPt;
        const LayoutEditingPolicy& newPolicy = policyFor(target, view);
        GeometryEditResult newResult = newPolicy.resolve(newCtx);
        // Zero-delta commit (start == end) against the fresh context - reuses the same,
        // already-tested placement logic a brand-new same-parent commit uses (writes fresh
        // AnchorLayoutParams for FreePosition, a real reorderChild()/grid-cell set otherwise),
        // rather than a bare applyPreview() that would skip that bookkeeping. Only ever
        // .doIt() is used from this - it isn't pushed onto undoStack_ itself.
        newui::UndoableAction newPlacement = newPolicy.commit(newCtx, newResult, newResult);

        GeometryDragContext oldCtx;
        oldCtx.view = view;
        oldCtx.parent = oldParent;
        oldCtx.startBounds = entry.startBounds;
        // Same reasoning, restoring the exact pre-drag placement under the original parent.
        newui::UndoableAction oldPlacement = oldPolicy->commit(oldCtx, entry.startResult, entry.startResult);

        newui::UndoableAction action;
        action.description = "Reparent Control";
        // Unlike an ordinary same-parent Move commit, this actually changes the tree's real
        // structure (which parent owns view) - viewDesignerModel_->refresh() is what Document
        // Outline's own TreeController re-derives its rows from (same call Add/Delete already
        // make for their own structural changes); without it, Outline keeps showing the
        // pre-reparent shape until something unrelated happens to trigger a refresh.
        action.doIt = [this, view, target, doIt = newPlacement.doIt]() {
            view->setParent(target);
            doIt();
            viewDesignerModel_->refresh();
            markDirty();
            rootView()->markDirty();
        };
        action.undoIt = [this, view, oldParent, doIt = oldPlacement.doIt]() {
            view->setParent(oldParent);
            doIt();
            viewDesignerModel_->refresh();
            markDirty();
            rootView()->markDirty();
        };
        return action;
    }

    namespace {
        // Recursive walk backing parentCandidatesFor() below - node == exclude short-circuits
        // before recursing into its children, so the whole subtree rooted at the View actually
        // being reparented (never a legal target for itself, per View::setParent()'s own cycle
        // guard) is skipped rather than just node itself. isRoot always includes
        // viewDesignerModel_->root() (rootViewProxy()) regardless of ToolboxRegistry::isContainer()
        // - it has no Layout of its own to satisfy that check, but Workspace's own Toolbox-add
        // fallback (targetParent = isContainer(selected) ? selected : rootViewProxy_) already
        // treats it as an always-valid container, so this matches that same convention.
        void collectParentCandidates(newui::SubView* node, const std::string& breadcrumb, newui::SubView* exclude,
            bool isRoot, std::vector<std::pair<newui::SubView*, std::string>>& out)
        {
            if (node == nullptr || node == exclude) {
                return;
            }
            std::string label = breadcrumb.empty() ? node->name() : breadcrumb + " > " + node->name();
            if (isRoot || ToolboxRegistry::isContainer(node)) {
                out.emplace_back(node, label);
            }
            for (newui::SubView* child : node->childViews()) {
                collectParentCandidates(child, label, exclude, false, out);
            }
        }
    }

    // Backs PropertiesGrid's own ParentPicker dropdown (PropertiesModel::Kind::ParentPicker) -
    // every real container view currently reachable, excluding view itself and its own
    // descendants (the same cycle guard View::setParent() already enforces, applied here too so
    // the dropdown never even offers an illegal choice), labeled with a full breadcrumb path
    // rather than a plain name() - names aren't guaranteed unique across the tree (two sibling
    // SubViews can easily share a default name), so a flat name list could be ambiguous.
    std::vector<std::pair<newui::SubView*, std::string>> DesignerView::parentCandidatesFor(newui::SubView* view) const
    {
        std::vector<std::pair<newui::SubView*, std::string>> candidates;
        collectParentCandidates(viewDesignerModel_->root(), std::string(), view, true, candidates);
        return candidates;
    }

    // Commits a Parent-dropdown pick through the exact same undo-aware reparent path the canvas
    // drag and Document Outline drag already use (disposition Into == "become a child of
    // newParent, appended at the end") - one shared code path, not a third, parallel
    // implementation of the same reparent-with-position-preserved logic.
    void DesignerView::handlePropertiesParentChangeRequested(newui::SubView* view, newui::SubView* newParent)
    {
        if (workspace_ == nullptr || workspace_->documentOutlinePane() == nullptr) {
            return;
        }
        handleOutlineDropRequested(*workspace_->documentOutlinePane(), view, newParent, DocumentOutlineDropDisposition::Into);
    }

    std::vector<newui::SubView*> DesignerView::reparentTargets() const
    {
        std::vector<newui::SubView*> targets;
        if (toolboxHover_.active) {
            targets.push_back(toolboxHover_.placement.target);
        }
        if (!moveDragStarted_) {
            return targets;
        }
        for (const MoveDragEntry& entry : moveDragEntries_) {
            if (entry.pendingReparentTarget != nullptr) {
                targets.push_back(entry.pendingReparentTarget);
            }
        }
        return targets;
    }

    newui::SyncReturn DesignerView::handleKeyDown(newui::View& /*sender*/, std::uint32_t keyMask,
        int /*keyCharVal*/, int /*repeatCount*/, std::uint32_t VKeyCode)
    {
        if (workspace_ == nullptr || !designerSurfaceShown() || !canvasOwnsKeyboard()) {
            return newui::SyncReturn::Ignored;
        }
        // While a menu item is selected, keys belong to the menu designer - the canvas commands
        // would act on its MenuBar. Undo/redo still apply.
        const bool undoKey = (keyMask & newui::kmCtrl) != 0 && (VKeyCode == static_cast<std::uint32_t>(newui::vkLetterZ) ||
                                                                VKeyCode == static_cast<std::uint32_t>(newui::vkLetterY));
        if (sourceMode_ && !undoKey) {
            return newui::SyncReturn::Ignored;   // the canvas is hidden
        }
        if (menuDesigner_ != nullptr && menuDesigner_->selectedItem() != nullptr && !undoKey) {
            return menuDesigner_->handleKeyDown(keyMask, VKeyCode) ? newui::SyncReturn::Handled : newui::SyncReturn::Ignored;
        }

        bool handled = false;
        if ((keyMask & newui::kmCtrl) != 0) {
            switch (VKeyCode) {
            // VKeyCode is newui's own translated key enum (newui::vk*), not a Windows VK_ code or ASCII.
            case newui::vkLetterC: handled = copySelection(); break;
            case newui::vkLetterX: handled = cutSelection(); break;
            case newui::vkLetterV: handled = pasteFromClipboard(); break;
            case newui::vkLetterD: handled = duplicateSelection(); break;
            case newui::vkLetterZ: handled = (keyMask & newui::kmShift) != 0 ? redo() : undo(); break;
            case newui::vkLetterY: handled = redo(); break;
            // z-order: newui doesn't translate the "[" / "]" keys on key-down, so PageUp/PageDown.
            case newui::vkPgUp:
                handled = reorderSelection((keyMask & newui::kmShift) != 0 ? ZOrderOp::BringToFront : ZOrderOp::BringForward);
                break;
            case newui::vkPgDown:
                handled = reorderSelection((keyMask & newui::kmShift) != 0 ? ZOrderOp::SendToBack : ZOrderOp::SendBackward);
                break;
            default: break;
            }
        } else if (VKeyCode == static_cast<std::uint32_t>(newui::vkDelete)) {
            handled = deleteSelection();
        }
        return handled ? newui::SyncReturn::Handled : newui::SyncReturn::Ignored;
    }

    bool DesignerView::designerSurfaceShown() const
    {
        return workspace_ == nullptr || workspace_->surface() == DesignerSurface::Designer;
    }

    bool DesignerView::canvasOwnsKeyboard() const
    {
        // UIInputManager::resolveClickFocusTarget() (called by RootView on every mouse-down) hands
        // focus to the nearest focusable View under the click, and to nothing for a click on
        // design-time content or empty space - so a click on the canvas clears focus, while a click
        // in a Properties field, the Outline or the Toolbox focuses that control. Nothing focused
        // therefore means the canvas has attention; otherwise the keys belong to the focused control
        // (Ctrl+C in a text field must copy text, not the selected control).
        const newui::RootView* root = rootView();
        return root != nullptr && root->focusedSubView() == nullptr;
    }

    bool DesignerView::deleteSelection(const std::string& description)
    {
        std::string label = description;
        std::vector<newui::SubView*> selected = viewDesignerController_->selected();
        if (selected.empty()) {
            return deleteSelectedComponent();
        }
        abandonMenuEdit();
        if (label.empty()) {
            label = selected.size() == 1 ? "Delete Control" : "Delete Controls";
        }

        // A selected view's real parent can be any real SubView in the
        // tree, not just rootViewProxy() directly (e.g. one nested inside
        // a container row) - removeChild()/addChild() must target that
        // real parent, not rootViewProxy() itself, or the view is left
        // attached where it already was (delete no-ops) and a later
        // undo re-attaches the same instance a second time, corrupting
        // the tree (two parents pointing at one child).
        struct Removed
        {
            newui::SubView* view;
            newui::View* parent;
            std::size_t index;   // among parent's children before the delete
        };
        std::vector<Removed> toDelete;
        for (newui::SubView* view : selected) {
            if (newui::View* parent = view->parent()) {
                const auto& siblings = parent->childViews();
                const auto at = std::find(siblings.begin(), siblings.end(), view);
                toDelete.push_back({ view, parent, static_cast<std::size_t>(at - siblings.begin()) });
            }
        }
        if (toDelete.empty()) {
            return false;
        }
        // Put back lowest index first, so each lands where it was.
        std::sort(toDelete.begin(), toDelete.end(), [](const Removed& a, const Removed& b) {
            return a.parent != b.parent ? a.parent < b.parent : a.index < b.index;
        });

        viewDesignerController_->clearSelection();

        newui::UndoableAction action;
        action.description = label;
        // Detached, not freed, so undo puts back the very same controls; the keeper frees them if
        // the step is dropped while they are out.
        action.doIt = [this, toDelete]() {
            for (const Removed& removed : toDelete) {
                removed.parent->removeChild(removed.view);
            }
            viewDesignerModel_->refresh();
            markDirty();
            rootView()->markDirty();
        };
        action.undoIt = [this, toDelete]() {
            for (const Removed& removed : toDelete) {
                removed.parent->addChild(removed.view);
                if (removed.index < removed.parent->childViews().size()) {
                    removed.parent->reorderChild(removed.view, removed.index);
                }
            }
            viewDesignerModel_->refresh();
            markDirty();
            rootView()->markDirty();
        };
        std::vector<newui::Component*> kept;
        for (const Removed& removed : toDelete) {
            kept.push_back(removed.view);
        }
        keepWhileDetached(action, kept);
        undoStack_.push(std::move(action));
        return true;
    }


    newui::SyncReturn DesignerView::handleMouseMove(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        if (sourceMode_ || !designerSurfaceShown()) {
            return newui::SyncReturn::Ignored;   // the canvas is hidden - its area belongs to the Source text or another surface
        }
        if (menuDesigner_ != nullptr && menuDesigner_->isDragging()) {
            menuDesigner_->dragTo(pt);
            return newui::SyncReturn::Handled;
        }
        // CanvasWell's own resize-guide drag takes priority - handleMouseDownForSelection() never
        // arms a move-drag at all once beginResizeDrag() has already claimed the click, so the two
        // gestures are mutually exclusive by construction; check first regardless.
        CanvasWell* canvasWell = workspace_ ? workspace_->canvasWell() : nullptr;
        if (canvasWell != nullptr && canvasWell->isResizingDrag()) {
            newui::Rect canvasWellBounds = SelectionOverlay::boundsInRootView(canvasWell);
            newui::Point canvasLocalPt(pt.x - canvasWellBounds.left(), pt.y - canvasWellBounds.top());
            canvasWell->continueResizeDrag(canvasLocalPt);
            // Same reasoning as setupUI()'s/load()'s own markDirty() calls -
            // nothing else asks Windows to repaint just because
            // continueResizeDrag() moved FrameProxy.
            rootView()->markDirty();
            return newui::SyncReturn::Handled;
        }

        if (!moveDragEntries_.empty()) {
            if (!moveDragStarted_) {
                // Squared-distance compare - same threshold test, no sqrt needed.
                newui::Point delta = pt - moveDragStartPt_;
                float distSq = delta.x * delta.x + delta.y * delta.y;
                if (distSq < kMoveDragThresholdPixels * kMoveDragThresholdPixels) {
                    return newui::SyncReturn::Ignored;
                }
                moveDragStarted_ = true;
            }

            for (MoveDragEntry& entry : moveDragEntries_) {
                GeometryDragContext ctx = dragContextFor(entry, pt);
                entry.lastResult = entry.policy->resolve(ctx);
                entry.lastPt = pt;
                entry.policy->applyPreview(ctx, entry.lastResult);

                // Cross-container reparenting - works for any source policy kind (FreePosition,
                // LinearReorder, GridCell), not just FreePosition: the within-parent
                // resolve()/applyPreview() above keeps running exactly as it always did (harmless
                // to keep computing a FlexLayout reorder/grid-cell placement even once the cursor
                // hovers over a different container - it just settles at whichever end/cell that
                // math lands on until a real drop happens). Always hit-tests (no "only once outside
                // parent's own bounds" gate - a real, caught bug: once parent is rootViewProxy()
                // itself, every nested sibling container is *within* its bounds, so that gate could
                // never fire for the "move a top-level child into a nested container" direction at
                // all) - findReparentTargetAt() already excludes entry.view's own subtree from the
                // hit-test, so this is cheap and correct even while hovering directly over the
                // dragged view's own live position. On drop, buildReparentAction() doesn't care what
                // the source policy was - only entry.startResult (already tracked regardless of
                // kind) and target's own policy matter.
                entry.pendingReparentTarget = nullptr;
                newui::SubView* candidate = findReparentTargetAt(pt, entry.view);
                if (candidate != nullptr && candidate != entry.parent) {
                    entry.pendingReparentTarget = candidate;
                }

                // Real per-drag cursor feedback, same "a plain arrow gives no sense a drag is even
                // happening" reasoning as Document Outline's own drag cursor - a hand once this
                // entry has found a real cross-container reparent target, an ordinary move
                // (four-way arrow) otherwise. Set directly on entry.view, the actual dragged
                // control - NOT root/sender: RootView::cursorTargetAt() (rootview.cpp) resolves
                // whichever View WM_SETCURSOR reads via a live hit-test whenever nothing is
                // captured (always true here, since a dragged canvas control is design-time
                // content, which capturedSubView_ never holds - see resolveInteractiveHit()), and
                // that hit-test always lands on the dragged view itself while its drag is live
                // (hitTestExcluding()'s own comment: the cursor never leaves its own bounds mid-
                // drag) - setting the cursor anywhere else is invisible, a real bug this
                // consolidation also fixes.
                beginDragCursor(entry.view,
                    entry.pendingReparentTarget != nullptr ? newui::CursorKind::Hand : newui::CursorKind::SizeAll);
            }

            // Same reasoning as this method's own CanvasWell-drag branch above - nothing else asks
            // Windows to repaint just because applyPreview() moved/reordered/re-celled these views
            // (or just because a drag cue now needs painting where it didn't before).
            rootView()->markDirty();
            return newui::SyncReturn::Handled;
        }

        // Neither gesture is active - root->onMouseMove fires for every mouse move anywhere in the
        // whole window, not just while actually hovering canvasWell, so only give it hover
        // feedback while pt is genuinely within its own real bounds (a real, found bug: this used
        // to call updateHoverCursor() unconditionally regardless of pt, so canvasWell's own
        // resize-guide hover/cursor logic ran - and kept resetting its cursor to Arrow - on every
        // single move, even while the cursor was over some other pane entirely that happens to sit
        // in front of/around its own screen area).
        if (canvasWell != nullptr) {
            newui::Rect canvasWellBounds = SelectionOverlay::boundsInRootView(canvasWell);
            if (canvasWellBounds.contains(pt)) {
                newui::Point canvasLocalPt(pt.x - canvasWellBounds.left(), pt.y - canvasWellBounds.top());
                canvasWell->updateHoverCursor(canvasLocalPt);
            }
        }
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn DesignerView::handleMouseUp(newui::View& sender, const newui::Point& pt,
        std::uint32_t btnMask, std::uint32_t keyMask)
    {
        if (menuDesigner_ != nullptr && menuDesigner_->isDragging()) {
            menuDesigner_->endDrag(pt);
            return newui::SyncReturn::Handled;
        }
        newui::SyncReturn result = handleMouseUpCore(sender, pt, btnMask, keyMask);
        if (menuDesigner_ != nullptr && menuDesigner_->isOpen()) {
            menuDesigner_->refresh();   // the bar may have moved
        }
        return result;
    }

    void DesignerView::handleMenuItemSelected(newui::MenuItem* item)
    {
        newui::Component* shown = item;
        if (shown == nullptr) {
            shown = menuDesigner_->menuBar();
        }
        workspace_->propertiesPane()->setSelection(shown);
        rootView()->markDirty();
    }

    newui::SyncReturn DesignerView::handleCanvasWellSizeChanged(newui::View& /*sender*/, const newui::Size& /*size*/)
    {
        if (menuDesigner_ != nullptr && menuDesigner_->isOpen()) {
            menuDesigner_->refresh();
        }
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn DesignerView::handleMouseUpCore(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        CanvasWell* canvasWell = workspace_ ? workspace_->canvasWell() : nullptr;
        if (canvasWell != nullptr && canvasWell->isResizingDrag()) {
            canvasWell->endResizeDrag();
            return newui::SyncReturn::Handled;
        }

        if (moveDragEntries_.empty()) {
            return newui::SyncReturn::Ignored;
        }

        std::vector<MoveDragEntry> entries = std::move(moveDragEntries_);
        moveDragEntries_.clear();
        bool started = moveDragStarted_;
        moveDragStarted_ = false;
        // Puts back each dragged view's own cursor - see handleMouseMove()'s own comment on why
        // the drag cursor has to be set on the actual dragged view, never root/sender.
        endDragCursors();

        // A plain click, or a real mouse-down/up pair that never crossed
        // kMoveDragThresholdPixels, leaves every view exactly where applyPreview() never touched -
        // skip pushing a no-op undo entry for it, matching Delete's own "nothing to do" early-outs
        // elsewhere in this file.
        if (!started) {
            return newui::SyncReturn::Ignored;
        }

        // One UndoableAction per dragged entry, each already resolved/committed against its own
        // real policy (a multi-select drag can freely mix FreePosition/LinearReorder/GridCell
        // entries, one per view's own parent) - composed below into a single combined step so a
        // multi-select Move still undoes/redoes as one action, matching every other multi-view
        // gesture in this file (see handleKeyDownForDelete()).
        std::vector<newui::UndoableAction> actions;
        actions.reserve(entries.size());
        for (const MoveDragEntry& entry : entries) {
            if (entry.pendingReparentTarget != nullptr && entry.pendingReparentTarget != entry.parent) {
                actions.push_back(buildReparentAction(entry, entry.pendingReparentTarget));
                continue;
            }
            GeometryDragContext ctx = dragContextFor(entry, pt);
            actions.push_back(entry.policy->commit(ctx, entry.startResult, entry.lastResult));
        }

        newui::UndoableAction action;
        action.description = actions.size() == 1 ? actions.front().description : "Move Controls";
        action.doIt = [this, actions]() {
            for (const newui::UndoableAction& sub : actions) {
                sub.doIt();
            }
            markDirty();
            rootView()->markDirty();
        };
        action.undoIt = [this, actions]() {
            for (auto it = actions.rbegin(); it != actions.rend(); ++it) {
                it->undoIt();
            }
            markDirty();
            rootView()->markDirty();
        };
        undoStack_.push(action);
        return newui::SyncReturn::Handled;
    }

    void DesignerView::addComponent(newui::Component* component)
    {
        if (component == nullptr) {
            return;
        }
        if (workspace_ == nullptr || sourceMode_) {
            component->free();
            return;
        }
        const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(*component));
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        component->setName(freshComponentName(*component));
        component->setDesignTime(true);

        newui::UndoableAction action;
        action.description = "Add " + (clazz != nullptr ? clazz->name() : std::string("Component"));
        action.doIt = [this, root, component]() {
            root->addComponent(component);
            viewDesignerModel_->refresh();
            selectComponent(component);
        };
        action.undoIt = [this, root, component]() {
            if (selectedComponent() == component) {
                selectComponent(nullptr);
            }
            root->removeComponent(component);
            viewDesignerModel_->refresh();
        };
        keepWhileDetached(action, { component });
        undoStack_.push(std::move(action));
    }

    std::string DesignerView::freshComponentName(const newui::Component& component)
    {
        std::string base = newui::ComponentProxy::classNameOf(component);
        if (base.empty()) {
            base = "component";
        }
        base[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(base[0])));
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        // A loaded file's component names aren't in the name manager: skip those too.
        std::string name = rootView()->nameManager().generateName(base);
        while (root->findComponent(name) != nullptr) {
            name = rootView()->nameManager().generateName(base);
        }
        return name;
    }

    bool DesignerView::renameComponent(newui::Component* component, const std::string& name)
    {
        if (component == nullptr || workspace_ == nullptr) {
            return false;
        }
        const bool identifier = !name.empty() && !std::isdigit(static_cast<unsigned char>(name[0])) &&
            std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
        if (!identifier) {
            setDelegateStatusMessage("\"" + name + "\" isn't a valid C++ name");
            return false;
        }
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        newui::Component* other = root->findComponent(name);
        if ((other != nullptr && other != component) || root->findView(name) != nullptr) {
            setDelegateStatusMessage("\"" + name + "\" is already used in this document");
            return false;
        }
        const std::string oldName = component->name();
        if (oldName == name) {
            return true;
        }
        auto apply = [this, component](const std::string& to) {
            component->setName(to);
            viewDesignerModel_->refresh();
            refreshDelegateRows();   // the Properties name row
            refreshSourceIfUnedited();
            markDirty();
        };
        newui::UndoableAction action;
        action.description = "Rename " + oldName;
        action.doIt = [apply, name] { apply(name); };
        action.undoIt = [apply, oldName] { apply(oldName); };
        keepWhileDetached(action, { component });
        undoStack_.push(std::move(action));
        return true;
    }

    std::vector<newui::Component*> DesignerView::trayComponents() const
    {
        if (workspace_ == nullptr) {
            return {};
        }
        return ComponentTray::trayComponentsOf(*workspace_->rootViewProxy());
    }

    void DesignerView::selectComponent(newui::Component* component)
    {
        if (workspace_ == nullptr) {
            return;
        }
        viewDesignerController_->clearSelection();
        workspace_->componentTray()->setSelected(component);
        // Not one of the tray's (gone meanwhile): nothing to show.
        newui::Component* shown = workspace_->componentTray()->selected();
        workspace_->propertiesPane()->setSelection(shown != nullptr ? shown : idleSelection());
        workspace_->documentOutlinePane()->setSelectedComponent(shown);
        rootView()->markDirty();
        notifyStateChanged();
    }

    newui::Component* DesignerView::selectedComponent() const
    {
        return workspace_ != nullptr ? workspace_->componentTray()->selected() : nullptr;
    }

    namespace
    {
        // Each place in obj that points at target through a settable component property ("name.property").
        void collectUses(newui::Component& obj, const newui::Component* target, std::vector<std::string>& out)
        {
            const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(obj));
            if (clazz == nullptr || &obj == target) {
                return;
            }
            void* instance = dynamic_cast<void*>(&obj);   // the most-derived object, which reflection expects
            std::vector<const newui::reflection::Property*> properties;
            clazz->allProperties(properties);
            for (const newui::reflection::Property* property : properties) {
                if (property->settableComponentClass() != nullptr && property->componentValue(instance) == target) {
                    out.push_back((obj.name().empty() ? clazz->name() : obj.name()) + "." + property->name());
                }
            }
        }

        void collectViewUses(newui::SubView& view, const newui::Component* target, std::vector<std::string>& out)
        {
            collectUses(view, target, out);
            for (newui::SubView* child : view.childViews()) {
                collectViewUses(*child, target, out);
            }
        }
    }

    std::vector<std::string> DesignerView::usesOf(const newui::Component* component) const
    {
        std::vector<std::string> uses;
        if (workspace_ == nullptr || component == nullptr) {
            return uses;
        }
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        for (newui::SubView* child : root->childViews()) {
            collectViewUses(*child, component, uses);
        }
        for (newui::Component* owned : root->components()) {
            if (ComponentTray::isTrayComponent(*owned)) {
                collectUses(*owned, component, uses);
            }
        }
        return uses;
    }

    namespace
    {
        bool isOfClass(const newui::Component& component, const newui::reflection::Class* clazz)
        {
            for (const newui::reflection::Class* c = newui::reflection::classinfo(typeid(component)); c != nullptr;
                 c = c->parentClass()) {
                if (c == clazz) {
                    return true;
                }
            }
            return false;
        }

        newui::Component* currentComponent(newui::Component& owner, const newui::reflection::Property& property)
        {
            return property.componentValue(dynamic_cast<void*>(&owner));
        }
    }

    PropertiesGrid::ComponentCandidates DesignerView::componentCandidatesFor(newui::Component* owner,
        const newui::reflection::Property* property) const
    {
        PropertiesGrid::ComponentCandidates candidates;
        const newui::reflection::Class* clazz = property != nullptr ? property->settableComponentClass() : nullptr;
        if (workspace_ == nullptr || owner == nullptr || clazz == nullptr) {
            return candidates;
        }
        newui::Component* current = currentComponent(*owner, *property);
        const bool currentIsOwn = current != nullptr && PropertiesModel::ownedWithin(*current, *owner);
        std::string currentLabel = "(none)";
        if (current != nullptr) {
            currentLabel = currentIsOwn ? "(own)" : (current->name().empty() ? "(unnamed)" : current->name());
        }
        candidates.push_back({ current, currentLabel });
        for (newui::Component* owned : workspace_->rootViewProxy()->components()) {
            if (owned != current && ComponentTray::isTrayComponent(*owned) && isOfClass(*owned, clazz)) {
                candidates.push_back({ owned, owned->name() });
            }
        }
        if (!currentIsOwn && !clazz->isAbstract()) {
            candidates.push_back({ nullptr, "(new own " + clazz->name() + ")" });
        }
        return candidates;
    }

    void DesignerView::changeComponent(newui::Component* owner, const newui::reflection::Property* property,
        newui::Component* target)
    {
        const newui::reflection::Class* clazz = property != nullptr ? property->settableComponentClass() : nullptr;
        if (workspace_ == nullptr || owner == nullptr || clazz == nullptr) {
            return;
        }
        newui::Component* current = currentComponent(*owner, *property);
        if (target == nullptr) {
            void* raw = nullptr;
            if (!clazz->isAbstract()) {
                clazz->createInstance(&raw);
            }
            target = raw != nullptr ? clazz->asComponent(raw) : nullptr;
            if (target == nullptr) {
                return;
            }
            target->setDesignTime(true);
        }
        if (target == current || !isOfClass(*target, clazz)) {
            return;
        }

        // The one going out, if owner made it, is taken from its owner first so the setter doesn't free it.
        auto apply = [this, owner, property](newui::Component* from, newui::Component* to) {
            if (from != nullptr && PropertiesModel::ownedWithin(*from, *owner)) {
                from->owner()->removeComponent(from);
            }
            property->setComponent(dynamic_cast<void*>(owner), to);
            viewDesignerModel_->refresh();
            if (auto* view = dynamic_cast<newui::SubView*>(owner)) {
                view->style().markDirty();
                view->updateLayout();
            }
            rootView()->markDirty();
            // The rows under the property are the new component's; rebuilt after the picker's own event is done.
            auto reselect = [this, owner] {
                if (workspace_->propertiesPane()->selected() == owner) {
                    workspace_->propertiesPane()->setSelection(owner);
                }
            };
            if (newui::RunLoop::current()) {
                newui::RunLoop::current().post(this, std::move(reselect));
            } else {
                reselect();
            }
        };
        newui::UndoableAction action;
        action.description = "Set " + property->name();
        action.doIt = [apply, current, target]() { apply(current, target); };
        action.undoIt = [apply, current, target]() { apply(target, current); };
        std::vector<newui::Component*> kept = { target };
        if (current != nullptr) {
            kept.push_back(current);
        }
        keepWhileDetached(action, kept);
        undoStack_.push(std::move(action));
    }

    bool DesignerView::deleteSelectedComponent()
    {
        newui::Component* component = selectedComponent();
        if (component == nullptr) {
            return false;
        }
        const std::vector<std::string> uses = usesOf(component);
        if (!uses.empty()) {
            setDelegateStatusMessage("Can't delete " + component->name() + ": " + uses.front() + " uses it");
            return false;
        }
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        newui::UndoableAction action;
        action.description = "Delete " + component->name();
        action.doIt = [this, root, component]() {
            if (selectedComponent() == component) {
                selectComponent(nullptr);
            }
            root->removeComponent(component);
            viewDesignerModel_->refresh();
        };
        action.undoIt = [this, root, component]() {
            root->addComponent(component);
            viewDesignerModel_->refresh();
            selectComponent(component);
        };
        keepWhileDetached(action, { component });
        undoStack_.push(std::move(action));
        return true;
    }

    newui::SyncReturn DesignerView::handleSelectionChanged(ViewDesignerController& sender)
    {
        if (workspace_ != nullptr) {
            workspace_->componentTray()->setSelected(nullptr);
            workspace_->propertiesPane()->setSelection(sender.primary() != nullptr ? sender.primary() : idleSelection());
            workspace_->documentOutlinePane()->setSelection(sender.selected());
            if (menuDesigner_ != nullptr) {
                if (auto* bar = dynamic_cast<newui::MenuBar*>(sender.primary())) {
                    menuDesigner_->open(bar);
                } else {
                    menuDesigner_->close();
                }
            }
        }
        notifyStateChanged();
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn DesignerView::handleOutlineSelectionActivated(DocumentOutline& /*sender*/,
        const std::vector<newui::SubView*>& views)
    {
        viewDesignerController_->setSelection(views);
        // Same reasoning as handleMouseDownForSelection()'s own markDirty()
        // call - nothing else repaints just because the overlay's selection
        // state changed.
        rootView()->markDirty();
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn DesignerView::handleOutlineDropRequested(DocumentOutline& /*sender*/,
        newui::SubView* dragged, newui::SubView* referenceRow, DocumentOutlineDropDisposition disposition)
    {
        if (dragged == nullptr || referenceRow == nullptr) {
            return newui::SyncReturn::Ignored;
        }
        newui::View* oldParent = dragged->parent();
        if (oldParent == nullptr) {
            return newui::SyncReturn::Ignored;
        }

        // Into means "become a child of referenceRow itself"; Before/After mean "become a
        // sibling of referenceRow, in referenceRow's own real parent" - referenceRow can never be
        // dragged itself or one of its own descendants (DocumentOutline::dropTargetAt() already
        // refuses that gesture outright), so newParent can never be dragged or a descendant of it
        // either.
        newui::View* newParent = disposition == DocumentOutlineDropDisposition::Into
            ? static_cast<newui::View*>(referenceRow) : referenceRow->parent();
        if (newParent == nullptr) {
            return newui::SyncReturn::Ignored;
        }

        // Desired index within newParent's real children once dragged is (or would be) taken out
        // of it - the same "list after the dragged view is removed" convention View::
        // reorderChild()/LinearReorderPolicy already use. Into always means "append at the end"
        // (the loop never breaks early, so targetIndex ends up counting every other real child);
        // Before/After mean "adjacent to referenceRow", computed identically whether newParent is
        // dragged's current parent (a pure reorder) or a different one (a position-precise
        // reparent).
        std::size_t targetIndex = 0;
        for (newui::SubView* sibling : newParent->childViews()) {
            if (sibling == dragged) {
                continue;
            }
            if (disposition != DocumentOutlineDropDisposition::Into && sibling == referenceRow) {
                break;
            }
            ++targetIndex;
        }
        if (disposition == DocumentOutlineDropDisposition::After) {
            ++targetIndex;
        }

        std::size_t startIndex = 0;
        for (newui::SubView* sibling : oldParent->childViews()) {
            if (sibling == dragged) {
                break;
            }
            ++startIndex;
        }

        if (newParent == oldParent && targetIndex == startIndex) {
            // A genuine no-op (already exactly there) - matches this file's own established
            // "don't push a no-op undo entry" restraint elsewhere (handleMouseUp, Delete).
            return newui::SyncReturn::Ignored;
        }

        if (newParent == oldParent) {
            // A pure reorder - no placement to preserve, the governing Layout already repaints
            // every sibling in its new position via updateLayout(), same as the canvas' own
            // LinearReorderPolicy.
            newui::UndoableAction action;
            action.description = "Reorder Control";
            action.doIt = [this, dragged, newParent, targetIndex]() {
                newParent->reorderChild(dragged, targetIndex);
                viewDesignerModel_->refresh();
                markDirty();
                rootView()->markDirty();
            };
            action.undoIt = [this, dragged, oldParent, startIndex]() {
                oldParent->reorderChild(dragged, startIndex);
                viewDesignerModel_->refresh();
                markDirty();
                rootView()->markDirty();
            };
            undoStack_.push(action);
            return newui::SyncReturn::Handled;
        }

        // Crosses a real parent boundary - same on-screen-position-preserving reparent this
        // handler always did for Into, now followed by an explicit reorderChild() to land at the
        // requested index (a no-op for Into, which already wants the end) instead of wherever
        // commit() would otherwise resolve/append it.
        //
        // No live drag here (see this method's own header comment) - dragged->bounds() right now
        // is both the undo target (oldCtx.startBounds below) and, converted into newParent's
        // local space, the "on-screen position preserved" placement buildReparentAction() itself
        // computes from a real drag's current point instead.
        newui::Rect startBounds = dragged->bounds();
        const LayoutEditingPolicy& oldPolicy = policyFor(oldParent, dragged);
        GeometryDragContext oldCtx;
        oldCtx.view = dragged;
        oldCtx.parent = oldParent;
        oldCtx.startBounds = startBounds;
        GeometryEditResult startResult = oldPolicy.resolve(oldCtx);

        newui::Rect viewRootLocalBounds = SelectionOverlay::boundsInRootView(dragged);
        newui::Point targetRootLocalOrigin = SelectionOverlay::boundsInRootView(newParent).pos();
        newui::Rect targetLocalBounds(
            viewRootLocalBounds.left() - targetRootLocalOrigin.x, viewRootLocalBounds.top() - targetRootLocalOrigin.y,
            viewRootLocalBounds.size().width, viewRootLocalBounds.size().height);

        GeometryDragContext newCtx;
        newCtx.view = dragged;
        newCtx.parent = newParent;
        newCtx.startBounds = targetLocalBounds;
        const LayoutEditingPolicy& newPolicy = policyFor(newParent, dragged);
        GeometryEditResult newResult = newPolicy.resolve(newCtx);
        newui::UndoableAction newPlacement = newPolicy.commit(newCtx, newResult, newResult);
        newui::UndoableAction oldPlacement = oldPolicy.commit(oldCtx, startResult, startResult);

        newui::UndoableAction action;
        action.description = "Reparent Control";
        action.doIt = [this, dragged, newParent, targetIndex, doIt = newPlacement.doIt]() {
            dragged->setParent(newParent);
            doIt();
            newParent->reorderChild(dragged, targetIndex);
            viewDesignerModel_->refresh();
            markDirty();
            rootView()->markDirty();
        };
        action.undoIt = [this, dragged, oldParent, startIndex, doIt = oldPlacement.doIt]() {
            dragged->setParent(oldParent);
            doIt();
            oldParent->reorderChild(dragged, startIndex);
            viewDesignerModel_->refresh();
            markDirty();
            rootView()->markDirty();
        };
        undoStack_.push(action);
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn DesignerView::handleDesignSurfaceChanged(Workspace& /*sender*/)
    {        
        viewDesignerModel_->refresh();
        markDirty();
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn DesignerView::handleViewDesignerModelChanged(newui::Model& /*sender*/)
    {
        workspace_->componentTray()->refresh();
        refreshSourceIfUnedited();
        notifyStateChanged();   // a controller may have come or gone
        return newui::SyncReturn::Handled;
    }

    // --- Source mode ---------------------------------------------------------------------

    std::string DesignerView::keepingTextBase(const std::string& written) const
    {
        if (textBase_.empty() || written.empty()) {
            return written;
        }
        const std::optional<std::wstring> kept = lex::json5::rewriteAs(utf8ToWide(textBase_), utf8ToWide(written));
        return kept ? wideToUtf8(*kept) : written;
    }

    std::string DesignerView::documentText() const
    {
        if (shape_ == DocumentShape::Fragment) {
            const std::vector<newui::SubView*>& top = workspace_->rootViewProxy()->childViews();
            if (top.size() == 1) {
                return keepingTextBase(fragmentText(*top.front()));
            }
            return newui::Bundle::instance().writeRootViewToText(*workspace_->rootViewProxy(), std::string(), /*designMode=*/true);
        }

        // The saved file's other top-level keys ride along, as they do on Save.
        std::string existing;
        if (document_ != nullptr && document_->hasFilePath()) {
            existing = readTextFile(document_->filePath());
        }
        return frameDocumentText(existing);
    }

    std::string DesignerView::frameDocumentText(const std::string& base) const
    {
        const std::string withTitle = newui::Bundle::withFrameTitle(
            dropLegacyControllerKey_ ? withoutLegacyControllerKey(base) : base, documentSettings_->title());
        return keepingTextBase(newui::Bundle::instance().writeRootViewToText(*workspace_->rootViewProxy(), withTitle,
                                                                             /*designMode=*/true));
    }

    DesignerView::ControllerChoice DesignerView::chooseController() const
    {
        ControllerChoice choice;
        if (workspace_ == nullptr || shape_ != DocumentShape::Frame) {
            return choice;
        }
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        std::vector<newui::Component*> owned;
        for (newui::Component* component : root->components()) {
            if (!component->isInternal()) {
                owned.push_back(component);
            }
        }
        auto decide = [&choice](std::vector<newui::Component*> found) {
            if (found.size() == 1) {
                choice.chosen = found.front();
            } else {
                choice.candidates = std::move(found);
            }
        };

        // 1. What the recorded delegates already name ("<name>@Class.method").
        std::vector<newui::Component*> named;
        for (const DesignerBinding& binding : collectRecordedBindings(*root)) {
            const std::string object = binding.binding.descriptor.substr(0, binding.binding.descriptor.find('@'));
            for (newui::Component* component : owned) {
                if (!object.empty() && component->name() == object &&
                    std::find(named.begin(), named.end(), component) == named.end()) {
                    named.push_back(component);
                }
            }
        }
        if (!named.empty()) {
            decide(std::move(named));
            return choice;
        }
        // 2. A RootController; 3. the application's own class, if there is only one.
        std::vector<newui::Component*> roots;
        std::vector<newui::Component*> proxies;
        for (newui::Component* component : owned) {
            if (dynamic_cast<newui::RootController*>(component) != nullptr) {
                roots.push_back(component);
            } else if (dynamic_cast<newui::ComponentProxy*>(component) != nullptr) {
                proxies.push_back(component);
            }
        }
        if (!roots.empty()) {
            decide(std::move(roots));
        } else if (!proxies.empty()) {
            decide(std::move(proxies));
        }
        return choice;
    }

    newui::Component* DesignerView::controllerComponent() const
    {
        return chooseController().chosen;
    }

    std::string DesignerView::ambiguousControllerMessage(const std::vector<newui::Component*>& candidates)
    {
        std::string names;
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            names += (i == 0 ? "" : (i + 1 == candidates.size() ? " and " : ", ")) + candidates[i]->name() + " (" +
                     newui::ComponentProxy::classNameOf(*candidates[i]) + ")";
        }
        return "no controller: " + names + " could each be it; wire an event to the one that is, or remove the others";
    }

    std::optional<ControllerRef> DesignerView::controllerRef() const
    {
        const newui::Component* component = controllerComponent();
        if (component == nullptr) {
            return std::nullopt;
        }
        ControllerRef ref;
        ref.className = newui::ComponentProxy::classNameOf(*component);
        ref.name = component->name();
        ref.header = classHeader(ref.className);
        return ref;
    }

    std::string DesignerView::classHeader(const std::string& className) const
    {
        auto created = createdHeaders_.find(className);
        if (created != createdHeaders_.end()) {
            return created->second;
        }
        std::string header;
        DesignerView& self = const_cast<DesignerView&>(*this);
        const std::string documentPath = document_ != nullptr && document_->hasFilePath() ? document_->filePath() : std::string();
        self.onFindClassHeader.syncCallFirst(self, documentPath, className, header);
        return header.empty() ? className + ".h" : header;
    }

    std::string DesignerView::controllerNameFor(const newui::ComponentProxy& component)
    {
        // Named after its class ("saveDialogController") unless that name is taken.
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        std::string name = component.typeName();
        if (name.empty()) {
            return freshComponentName(component);
        }
        name[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[0])));
        return root->findComponent(name) == nullptr && root->findView(name) == nullptr ? name : freshComponentName(component);
    }

    namespace
    {
        void collectDescribed(newui::Component& component, std::vector<newui::Component*>& out)
        {
            out.push_back(&component);
            if (auto* view = dynamic_cast<newui::View*>(&component)) {
                for (newui::SubView* child : view->childViews()) {
                    if (child != nullptr) {
                        collectDescribed(*child, out);
                    }
                }
            }
        }
    }

    void DesignerView::convertLegacyController(const LegacyControllerKey& legacy)
    {
        if (workspace_ == nullptr || shape_ != DocumentShape::Frame) {
            return;
        }
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        auto* component = new newui::ComponentProxy();
        component->setTypeName(legacy.className);
        component->setDesignTime(true);
        component->setName(controllerNameFor(*component));
        if (!legacy.header.empty()) {
            createdHeaders_[legacy.className] = legacy.header;
        }

        // "this@Class.method" -> "<name>@Class.method", on every view and on the root's own components.
        struct Rewrite
        {
            newui::Component* owner;
            const newui::reflection::Delegate* delegate;
            std::string before;
            std::string after;
        };
        std::vector<newui::Component*> described;
        for (newui::SubView* child : root->childViews()) {
            collectDescribed(*child, described);
        }
        for (newui::Component* owned : root->components()) {
            if (!owned->isInternal() && dynamic_cast<newui::View*>(owned) == nullptr) {
                described.push_back(owned);
            }
        }
        const std::string oldPrefix = "this@" + legacy.className + ".";
        const std::string newPrefix = component->name() + "@" + legacy.className + ".";
        std::vector<Rewrite> rewrites;
        for (newui::Component* owner : described) {
            const newui::reflection::Class* clazz = newui::reflection::classinfo(std::type_index(typeid(*owner)));
            if (clazz == nullptr) {
                continue;
            }
            std::vector<const newui::reflection::Delegate*> delegates;
            clazz->allDelegates(delegates);
            for (const newui::reflection::Delegate* delegate : delegates) {
                for (const std::string& descriptor : delegate->describedListeners(dynamic_cast<void*>(owner))) {
                    if (descriptor.compare(0, oldPrefix.size(), oldPrefix) == 0) {
                        rewrites.push_back({ owner, delegate, descriptor, newPrefix + descriptor.substr(oldPrefix.size()) });
                    }
                }
            }
        }

        newui::UndoableAction action;
        action.description = "Convert the controller to a component (" + legacy.className + ")";
        action.doIt = [this, root, component, rewrites]() {
            root->addComponent(component);
            for (const Rewrite& r : rewrites) {
                r.delegate->removeDescriptorListener(dynamic_cast<void*>(r.owner), r.before);
                r.delegate->addDescriptorListener(dynamic_cast<void*>(r.owner), r.after);
            }
            dropLegacyControllerKey_ = true;
            viewDesignerModel_->refresh();
            markDirty();
        };
        action.undoIt = [this, root, component, rewrites]() {
            if (selectedComponent() == component) {
                selectComponent(nullptr);
            }
            for (const Rewrite& r : rewrites) {
                r.delegate->removeDescriptorListener(dynamic_cast<void*>(r.owner), r.after);
                r.delegate->addDescriptorListener(dynamic_cast<void*>(r.owner), r.before);
            }
            root->removeComponent(component);
            dropLegacyControllerKey_ = false;
            viewDesignerModel_->refresh();
            markDirty();
        };
        keepWhileDetached(action, { component });
        undoStack_.push(std::move(action));
    }

    void DesignerView::addControllerComponent(const std::string& className)
    {
        if (workspace_ == nullptr || sourceMode_) {
            return;
        }
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        auto* component = new newui::ComponentProxy();
        component->setTypeName(className);
        component->setDesignTime(true);
        component->setName(controllerNameFor(*component));

        newui::UndoableAction action;
        action.description = "Add " + className;
        action.doIt = [this, root, component]() {
            root->addComponent(component);
            viewDesignerModel_->refresh();
            markDirty();
        };
        action.undoIt = [this, root, component]() {
            if (selectedComponent() == component) {
                selectComponent(nullptr);
            }
            root->removeComponent(component);
            viewDesignerModel_->refresh();
            markDirty();
        };
        keepWhileDetached(action, { component });
        undoStack_.push(std::move(action));
    }

    CreateControllerStatus DesignerView::createController(const std::string& className, const std::string& header)
    {
        if (document_ == nullptr || !document_->hasFilePath() || shape_ != DocumentShape::Frame) {
            return CreateControllerStatus::NoDocument;
        }
        const CreateControllerStatus status = CodeToolsVsix::createController(
            std::filesystem::path(utf8ToWide(document_->filePath())), className, header);
        if (status == CreateControllerStatus::Created || status == CreateControllerStatus::Adopted) {
            createdHeaders_[className] = header;
            const std::optional<ControllerRef> existing = controllerRef();
            if (!existing || existing->className != className) {
                addControllerComponent(className);
            }
        }
        return status;
    }

    void DesignerView::wireDelegate(newui::Component& view, const std::string& delegateName,
                                      const std::string& handlerName, std::function<void(WireResult)> done,
                                      bool reuseExisting)
    {
        WireResult result;
        if (document_ == nullptr || !document_->hasFilePath() || shape_ != DocumentShape::Frame) {
            result.status = WireStatus::NoDocument;
            done(std::move(result));
            return;
        }
        const std::optional<ControllerRef> controller = controllerRef();
        if (!controller) {
            result.status = WireStatus::NoController;
            done(std::move(result));
            return;
        }
        const newui::reflection::Class* clazz = newui::reflection::classinfo(std::type_index(typeid(view)));
        if (clazz == nullptr) {
            result.status = WireStatus::UnknownDelegate;
            done(std::move(result));
            return;
        }

        if (verifyState_ == nullptr) {
            verifyState_ = std::make_shared<VerifyState>();
        }
        std::shared_ptr<VerifyState> state = verifyState_;
        CodeToolsVsix::wireDelegate(documentEditService(), std::filesystem::path(utf8ToWide(document_->filePath())),
            *controller, view, view.name(), *clazz, delegateName, handlerName,
            [this, state, done = std::move(done)](WireResult wired) mutable
            {
                if (state->alive && wired.status == WireStatus::Ok) {
                    document_->markModified();   // the control now records a mapping the file doesn't have yet
                    verifyControllerBindings();
                }
                done(std::move(wired));
            },
            reuseExisting);
    }

    namespace
    {
        // "<controller>@Class.method" -> "method" for the controller's own methods; empty otherwise.
        std::string handlerOnController(const std::string& descriptor, const ControllerRef& controller)
        {
            const std::string prefix = controller.descriptorPrefix();
            return descriptor.compare(0, prefix.size(), prefix) == 0 ? descriptor.substr(prefix.size()) : std::string();
        }
    }

    std::vector<std::string> DesignerView::reusableHandlers(const newui::Component& view, const std::string& delegateName) const
    {
        std::vector<std::string> names;
        const std::optional<ControllerRef> controller = controllerRef();
        if (!controller || document_ == nullptr || !document_->hasFilePath()) {
            return names;
        }
        std::string text = controllerHeaderText_;
        if (text.empty()) {
            const paths::CheckedPath header = controllerHeader();
            if (!header.isLocal()) {
                return names;
            }
            text = readTextFile(std::filesystem::path(header.str()).u8string());
        }

        std::vector<std::string> already;
        if (const newui::reflection::Class* clazz = newui::reflection::classinfo(std::type_index(typeid(view)))) {
            std::vector<const newui::reflection::Delegate*> delegates;
            clazz->allDelegates(delegates);
            for (const newui::reflection::Delegate* delegate : delegates) {
                if (delegate->name() == delegateName) {
                    for (const std::string& descriptor : delegate->describedListeners(dynamic_cast<void*>(const_cast<newui::Component*>(&view)))) {
                        already.push_back(handlerOnController(descriptor, *controller));
                    }
                }
            }
        }
        for (const ControllerMethod& method : controllerMethods(text, controller->className)) {
            if (std::find(already.begin(), already.end(), method.name) == already.end()) {
                names.push_back(method.name);
            }
        }
        return names;
    }

    void DesignerView::openHandlerSource(const std::string& descriptor)
    {
        const std::optional<ControllerRef> controller = controllerRef();
        if (!controller || document_ == nullptr || !document_->hasFilePath()) {
            return;
        }
        const std::string handler = handlerOnController(descriptor, *controller);
        if (handler.empty()) {
            setDelegateStatusMessage(PropertiesModel::handlerLabelOf(descriptor, controller->name) + " isn't a method of " +
                                     controller->className);
            return;
        }
        const paths::CheckedPath header = controllerHeader();
        if (!header.isLocal()) {
            setDelegateStatusMessage(controllerHeaderNotLocalMessage(header));
            return;
        }
        const std::filesystem::path headerPath(header.str());
        const std::string text = controllerHeaderText_.empty() ? readTextFile(headerPath.u8string()) : controllerHeaderText_;
        for (const ControllerMethod& method : controllerMethods(text, controller->className)) {
            if (method.name != handler) {
                continue;
            }
            const std::size_t column = utf16Column(text, method.line, method.column);
            bool opened = false;
            onOpenLocation.syncCallFirst(*this, headerPath.wstring(), method.line, column, opened);
            if (opened) {
                return;
            }
            setDelegateStatusMessage(controller->header + ":" + std::to_string(method.line) + "  " + handler);
            return;
        }
        setDelegateStatusMessage("Can't find " + handler + " in " + controller->header);
    }

    void DesignerView::unwireDelegate(newui::Component& view, const std::string& delegateName, const std::string& descriptor)
    {
        const std::optional<ControllerRef> controller = controllerRef();
        if (!controller || document_ == nullptr || !document_->hasFilePath()) {
            return;
        }
        const newui::reflection::Class* clazz = newui::reflection::classinfo(std::type_index(typeid(view)));
        if (clazz == nullptr) {
            return;
        }
        if (verifyState_ == nullptr) {
            verifyState_ = std::make_shared<VerifyState>();
        }
        std::shared_ptr<VerifyState> state = verifyState_;
        const std::string label = PropertiesModel::handlerLabelOf(descriptor, controller->name);
        CodeToolsVsix::unwireDelegate(documentEditService(), std::filesystem::path(utf8ToWide(document_->filePath())),
            *controller, view, view.name(), *clazz, delegateName, descriptor,
            [this, state, delegateName, label](UnwireStatus status) {
                if (!state->alive) {
                    return;
                }
                switch (status) {
                case UnwireStatus::Ok:
                    setDelegateStatusMessage("Unwired " + label + " from " + delegateName + " (the handler stays in the controller)");
                    break;
                case UnwireStatus::DocumentOnly:
                    setDelegateStatusMessage("Removed " + label + " from " + delegateName +
                                             " - no matching .add() line was found in the controller");
                    break;
                case UnwireStatus::HeaderUnreadable:
                    setDelegateStatusMessage("Can't read the controller's header");
                    break;
                case UnwireStatus::HeaderNotLocal:
                    setDelegateStatusMessage("The controller header is not on this computer: nothing was changed");
                    break;
                default:
                    setDelegateStatusMessage("Couldn't edit the controller's header");
                    break;
                }
                if (status == UnwireStatus::Ok || status == UnwireStatus::DocumentOnly) {
                    document_->markModified();
                    verifyControllerBindings();
                }
                refreshDelegateRows();
            });
    }

    void DesignerView::setDelegateStatusMessage(std::string message)
    {
        delegateStatusMessage_ = std::move(message);
        if (workspace_ != nullptr && workspace_->undoRedoStatusLabel() != nullptr) {
            workspace_->undoRedoStatusLabel()->setText(delegateStatusMessage_);
        }
    }

    void DesignerView::installDialogPrompts()
    {
        connect(onNewControllerPrompt, [this](DesignerView&, const std::filesystem::path& documentPath, const std::string& className,
                                              const std::string& header, std::optional<ControllerRef>& choice) {
            NewControllerDialog dialog;
            dialog.setContext(documentPath, className, header);
            if (dialog.showModal(rootView()) != newui::DialogResult::Ok) {
                choice.reset();
            } else {
                choice = dialog.choice();
            }
            return newui::SyncReturn::Handled;
        });
    }

    void DesignerView::refreshDelegateRows()
    {
        if (workspace_ == nullptr) {
            return;
        }
        workspace_->propertiesPane()->treeView()->style().markDirty();   // the row text is read at paint time
        rootView()->markDirty();
    }

    void DesignerView::activateDelegate(newui::Component& view, const std::string& delegateName,
                                          const std::vector<std::string>& recorded)
    {
        if (!recorded.empty()) {
            const std::optional<ControllerRef> controller = controllerRef();
            setDelegateStatusMessage(delegateName + " is already wired to " +
                                     PropertiesModel::handlerLabelOf(recorded.front(), controller ? controller->name : std::string()));
            return;
        }
        wireDelegateAs(view, delegateName, std::string());
    }

    std::string DesignerView::defaultHandlerNameFor(const newui::Component& view, const std::string& delegateName)
    {
        return cpptools_codegen::defaultHandlerName(view.name(), delegateName);
    }

    bool DesignerView::canCreateController() const
    {
        if (document_ == nullptr || !document_->hasFilePath() || shape_ != DocumentShape::Frame) {
            return false;
        }
        const ControllerChoice choice = chooseController();
        return choice.chosen == nullptr && choice.candidates.empty();
    }

    bool DesignerView::ensureController()
    {
        if (document_ == nullptr || !document_->hasFilePath() || shape_ != DocumentShape::Frame) {
            setDelegateStatusMessage("Save the document first - its controller is created next to it");
            return false;
        }

        if (const ControllerChoice choice = chooseController(); choice.chosen == nullptr && choice.candidates.size() > 1) {
            setDelegateStatusMessage(ambiguousControllerMessage(choice.candidates));
            return false;
        }
        if (!controllerRef()) {
            const std::filesystem::path documentPath(utf8ToWide(document_->filePath()));
            std::string className = defaultControllerClassName(documentPath);
            std::string header = className + ".h";
            // A header that already defines the class is simply used - nothing to ask.
            std::error_code existsError;
            const paths::CheckedPath headerPath = controllerHeaderPath(documentPath, header);
            const bool adoptsExisting = headerPath.isLocal() && std::filesystem::exists(std::filesystem::path(headerPath.str()), existsError) &&
                checkNewController(documentPath, className, header).ok;
            if (!adoptsExisting) {
                std::optional<ControllerRef> chosen = ControllerRef{className, header};
                onNewControllerPrompt.syncCallFirst(*this, documentPath, className, header, chosen);
                if (!chosen) {
                    setDelegateStatusMessage("Cancelled - no controller created");
                    return false;
                }
                className = chosen->className;
                header = chosen->header;
            }
            switch (createController(className, header)) {
            case CreateControllerStatus::Created:
            case CreateControllerStatus::Adopted:
                setDelegateStatusMessage("The controller is " + className + " in " + header);
                break;
            case CreateControllerStatus::ExistsWithout:
                setDelegateStatusMessage(header + " already exists but doesn't define " + className);
                return false;
            case CreateControllerStatus::WriteFailed:
                setDelegateStatusMessage("Couldn't create " + header);
                return false;
            case CreateControllerStatus::NotLocal:
                setDelegateStatusMessage(controllerHeaderNotLocalMessage(controllerHeaderPath(documentPath, header)));
                return false;
            default:
                setDelegateStatusMessage("Couldn't create a controller for this document");
                return false;
            }
        }

        if (!controllerRef()) {
            setDelegateStatusMessage("Couldn't create a controller for this document");
            return false;
        }
        return true;
    }

    void DesignerView::wireDelegateAs(newui::Component& view, const std::string& delegateName, const std::string& handlerName,
                                        bool reuseExisting)
    {
        if (!handlerName.empty()) {
            const bool identifier = !std::isdigit(static_cast<unsigned char>(handlerName[0])) &&
                std::all_of(handlerName.begin(), handlerName.end(), [](char c) {
                    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                });
            if (!identifier) {
                setDelegateStatusMessage("\"" + handlerName + "\" isn't a valid C++ name");
                return;
            }
        }
        if (!ensureController()) {
            return;
        }
        const std::optional<ControllerRef> controller = controllerRef();
        const std::string controllerClass = controller->className;
        wireDelegate(view, delegateName, handlerName,
            [this, delegateName, controllerClass](WireResult result) {
                switch (result.status) {
                case WireStatus::Ok:
                    setDelegateStatusMessage("Wired " + delegateName + " to " + controllerClass + "::" + result.handlerName);
                    break;
                case WireStatus::HandlerExists:
                    setDelegateStatusMessage(controllerClass + " already has " + result.handlerName);
                    break;
                case WireStatus::HandlerNotFound:
                    setDelegateStatusMessage(controllerClass + " has no " + result.handlerName);
                    break;
                case WireStatus::HeaderUnreadable:
                    setDelegateStatusMessage("Can't read the controller's header");
                    break;
                case WireStatus::HeaderNotLocal:
                    setDelegateStatusMessage("The controller header is not on this computer: nothing was changed");
                    break;
                case WireStatus::ControllerClassMissing:
                    setDelegateStatusMessage("The controller's header doesn't define " + controllerClass);
                    break;
                case WireStatus::UnknownDelegate:
                    setDelegateStatusMessage("Can't wire " + delegateName);
                    break;
                case WireStatus::EditFailed:
                    setDelegateStatusMessage("Couldn't edit the controller's header (status " +
                                             std::to_string(static_cast<int>(result.editStatus)) + ")");
                    break;
                default:
                    setDelegateStatusMessage("Can't wire " + delegateName + " here");
                    break;
                }
                refreshDelegateRows();
            },
            reuseExisting);
    }

    void DesignerView::verifyControllerBindings()
    {
        verifyControllerBindingsFor(document_ != nullptr && document_->hasFilePath() ? document_->filePath() : std::string());
    }

    void DesignerView::finishBindingVerification(std::vector<VerifiedBinding> results,
                                                   std::vector<cpptools::Diagnostic> diagnostics,
                                                   std::string headerText, unsigned generation)
    {
        if (verifyState_ == nullptr || generation != verifyState_->generation) {
            return;   // superseded by a newer check
        }
        bindingChecks_ = std::move(results);
        controllerHeaderText_ = std::move(headerText);

        // What's worth showing: warnings and errors written in the header itself - not notes, and not
        // whatever the headers it includes complain about.
        controllerIssues_.clear();
        for (cpptools::Diagnostic& diagnostic : diagnostics) {
            if (diagnostic.fromMainFile && diagnostic.severity != cpptools::Severity::Note) {
                controllerIssues_.push_back(std::move(diagnostic));
            }
        }
        refreshIssuesIndicator();
        onBindingsVerified(*this);
    }

    void DesignerView::refreshIssuesIndicator()
    {
        if (workspace_ == nullptr || workspace_->issuesLabel() == nullptr) {
            return;
        }
        newui::Label* label = workspace_->issuesLabel();
        const std::size_t count = controllerIssues_.size();
        label->setVisible(count > 0);
        if (count > 0) {
            label->setText(std::to_string(count) + (count == 1 ? " problem" : " problems"));
        }
        workspace_->statusBar()->style().markDirty();
        rootView()->markDirty();
    }

    void DesignerView::showControllerIssues()
    {
        newui::Label* label = workspace_ != nullptr ? workspace_->issuesLabel() : nullptr;
        const std::optional<ControllerRef> controller = controllerRef();
        if (label == nullptr || controllerIssues_.empty()) {
            return;
        }
        std::vector<IssuePeek> peeks = buildIssuePeeks(controllerIssues_, controllerHeaderText_);
        const std::string title = controller ? std::filesystem::u8path(controller->header).filename().u8string()
                                             : std::string("Controller");
        const newui::Rect anchor = label->localToScreen(label->getClientBounds());

        // Posted, never inline: this runs inside the label's mouse-down dispatch, and RootView's
        // mouse-down tail would steal focus straight back from a popup created now (see
        // PropertiesGrid::openDelegatePicker()).
        auto show = [this, label, anchor, title, peeks = std::move(peeks)]() mutable {
            IssuesPopup* popup = IssuesPopup::show(*label, anchor, title, std::move(peeks));
            if (popup == nullptr) {
                return;
            }
            connect(popup->onOpen, [this](IssuesPopup&, std::size_t index) {
                // After the popup is gone: this runs inside its own click.
                if (newui::RunLoop::current()) {
                    newui::RunLoop::current().post(this, [this, index] { openIssue(index); });
                } else {
                    openIssue(index);
                }
                return newui::SyncReturn::Handled;
            });
        };
        if (newui::RunLoop::current()) {
            newui::RunLoop::current().post(this, std::move(show));
        } else {
            show();
        }
    }

    void DesignerView::openIssue(std::size_t index)
    {
        const std::optional<ControllerRef> controller = controllerRef();
        if (index >= controllerIssues_.size()) {
            return;
        }
        const cpptools::Diagnostic& issue = controllerIssues_[index];
        if (!controller || document_ == nullptr || !document_->hasFilePath()) {
            setDelegateStatusMessage(issue.message);   // not in a header: nothing to open
            return;
        }
        const paths::CheckedPath header = controllerHeader();
        if (!header.isLocal()) {
            setDelegateStatusMessage(issue.message);
            return;
        }
        const std::filesystem::path headerPath(header.str());
        // The host counts UTF-16 columns; clang counted UTF-8 bytes.
        const std::size_t column = utf16Column(controllerHeaderText_, issue.location.line, issue.location.column);
        bool opened = false;
        onOpenLocation.syncCallFirst(*this, headerPath.wstring(), issue.location.line, column, opened);
        if (opened) {
            return;
        }
        // Nothing here can open a file at a line: say where it is.
        setDelegateStatusMessage(controller->header + ":" + std::to_string(issue.location.line) + ":" +
                                 std::to_string(issue.location.column) + "  " + issue.message);
    }

    void DesignerView::verifyControllerBindingsFor(const std::string& documentPath)
    {
        if (workspace_ == nullptr) {
            return;
        }
        if (verifyState_ == nullptr) {
            verifyState_ = std::make_shared<VerifyState>();
        }
        const unsigned generation = ++verifyState_->generation;

        std::vector<DesignerBinding> bindings = collectRecordedBindings(*workspace_->rootViewProxy());
        const std::optional<ControllerRef> controller = controllerRef();
        if (!controller) {
            std::vector<cpptools::Diagnostic> issues;
            const ControllerChoice choice = chooseController();
            if (choice.candidates.size() > 1) {
                cpptools::Diagnostic issue;
                issue.severity = cpptools::Severity::Error;
                issue.message = ambiguousControllerMessage(choice.candidates);
                issues.push_back(std::move(issue));
            }
            finishBindingVerification({}, std::move(issues), std::string(), generation);   // clears the last result
            return;
        }
        if (documentPath.empty()) {
            finishBindingVerification({}, {}, std::string(), generation);   // nothing to check: clears the last result
            return;
        }
        // A header on a share (or a link to one) is never read: reading it sends the user's sign-in to that host.
        const paths::CheckedPath header = controllerHeaderPath(std::filesystem::path(utf8ToWide(documentPath)), controller->header);
        if (!header.isLocal()) {
            cpptools::Diagnostic issue;
            issue.severity = cpptools::Severity::Error;
            issue.message = controllerHeaderNotLocalMessage(header);
            const std::string message = issue.message;
            finishBindingVerification(unverifiableBindings(bindings, message), { std::move(issue) }, std::string(), generation);
            return;
        }
        if (bindings.empty()) {
            finishBindingVerification({}, {}, std::string(), generation);
            return;
        }

        const std::filesystem::path headerPath(header.str());
        const std::string className = controller->className;
        const std::string controllerName = controller->name;
        std::shared_ptr<VerifyState> state = verifyState_;
        newui::RunLoop& loop = newui::RunLoop::current();
        newui::RunLoop* runLoop = loop ? &loop : nullptr;

        // The header's text comes through the edit service, so an unsaved edit in an open editor is
        // what gets checked. The editor and disk routes answer at once; a host may answer later.
        documentEditService().getText(headerPath,
            [this, state, generation, bindings = std::move(bindings), className, controllerName, headerPath, runLoop]
            (EditStatus status, DocumentSnapshot snapshot) mutable
            {
                if (!state->alive || generation != state->generation) {
                    return;
                }
                if (status != EditStatus::Ok) {
                    finishBindingVerification(
                        unverifiableBindings(bindings, "the controller's header can't be read (status " +
                                                      std::to_string(static_cast<int>(status)) + "): " + headerPath.u8string()),
                        {}, std::string(), generation);
                    return;
                }

                struct Verified
                {
                    std::vector<VerifiedBinding> results;
                    std::vector<cpptools::Diagnostic> diagnostics;
                    std::string headerText;
                };
                auto verify = [bindings, className, controllerName, headerPath, text = wideToUtf8(snapshot.text)]() {
                    Verified verified;
                    verified.results = verifyBindings(bindings, className, controllerName, text,
                                                      WorkspaceInfo::instance().compileFlagsFor(headerPath.u8string()).args,
                                                      &verified.diagnostics);
                    verified.headerText = text;
                    return verified;
                };
                if (runLoop == nullptr) {
                    Verified verified = verify();
                    finishBindingVerification(std::move(verified.results), std::move(verified.diagnostics),
                                              std::move(verified.headerText), generation);
                    return;
                }
                // libclang on real headers takes seconds: off this thread, result back onto it.
                std::thread([this, state, generation, runLoop, verify]() {
                    Verified verified = verify();
                    runLoop->post([this, state, generation, verified = std::move(verified)]() mutable {
                        if (state->alive && generation == state->generation) {
                            finishBindingVerification(std::move(verified.results), std::move(verified.diagnostics),
                                                      std::move(verified.headerText), generation);
                        }
                    });
                }).detach();
            });
    }

    paths::CheckedPath DesignerView::controllerHeader() const
    {
        const std::optional<ControllerRef> controller = controllerRef();
        if (!controller || document_ == nullptr || !document_->hasFilePath()) {
            return paths::CheckedPath::check(std::wstring());
        }
        return controllerHeaderPath(std::filesystem::path(utf8ToWide(document_->filePath())), controller->header);
    }

    bool DesignerView::applyDocumentText(const std::string& text, std::string* error)
    {
        DocumentShape incomingShape = DocumentShape::Frame;
        if (!detectShape(text, incomingShape, error)) {
            return false;
        }
        if (incomingShape != shape_) {
            if (error != nullptr) {
                *error = shape_ == DocumentShape::Fragment
                    ? "this document is a View fragment - it can't be changed into a Frame here"
                    : "this document is a Frame - it can't be changed into a View fragment here";
            }
            return false;
        }

        // Read into a scratch surface first: a text that doesn't parse changes nothing.
        std::vector<newui::SubView*> incoming;
        std::vector<newui::Component*> incomingComponents;   // the scratch root's "components": the tray's
        newui::Size clientSize;
        if (shape_ == DocumentShape::Fragment) {
            newui::SubView* fragment = DesignerClipboard::create(text);
            if (fragment == nullptr) {
                if (error != nullptr) {
                    *error = "the document's root is not a View the designer can edit";
                }
                return false;
            }
            clientSize = placeFragmentOnCanvas(*fragment);
            incoming.push_back(fragment);
        } else {
            auto* scratch = new newui::RootViewProxy();
            if (!newui::Bundle::instance().loadRootViewFromText(*scratch, text, /*designMode=*/true, error)) {
                scratch->free();
                return false;
            }
            incoming = scratch->childViews();
            for (newui::SubView* child : incoming) {
                scratch->removeChild(child);
            }
            // Taken out before the scratch goes, or they'd be freed with it while the new views still use them.
            for (newui::Component* component : std::vector<newui::Component*>(scratch->components())) {
                if (ComponentTray::isTrayComponent(*component)) {
                    scratch->removeComponent(component);
                    incomingComponents.push_back(component);
                }
            }
            clientSize = scratch->bounds().size();
            scratch->free();
        }

        abandonMenuEdit();
        newui::RootViewProxy* surface = workspace_->rootViewProxy();
        const std::vector<newui::SubView*> outgoing = surface->childViews();
        std::vector<newui::Component*> outgoingComponents;
        if (shape_ == DocumentShape::Frame) {
            for (newui::Component* component : surface->components()) {
                if (ComponentTray::isTrayComponent(*component)) {
                    outgoingComponents.push_back(component);
                }
            }
        }
        const bool hasClientSize = clientSize.width > 0.0f && clientSize.height > 0.0f;
        const newui::Size newFrameSize = hasClientSize
            ? newui::Size(clientSize.width, clientSize.height + newui::FrameProxy::kTitleBarHeight) : newui::Size();
        const newui::Size oldFrameSize = workspace_->frameProxy()->bounds().size();
        const std::string oldTitle = documentSettings_->title();
        std::string newTitle = oldTitle;
        if (shape_ == DocumentShape::Fragment) {
            newTitle = incoming.front()->name();
        } else {
            newTitle = newui::Bundle::frameTitleFromText(text);
        }

        // Swaps whole trees rather than rebuilding: the detached one is kept alive by this
        // action, so undoing restores the very same controls earlier undo steps refer to.
        auto swapIn = [this, surface](const std::vector<newui::SubView*>& in, const std::vector<newui::SubView*>& out,
                          const std::vector<newui::Component*>& inComponents,
                          const std::vector<newui::Component*>& outComponents,
                          const newui::Size& frameSize, const std::string& title) {
            viewDesignerController_->clearSelection();
            selectComponent(nullptr);
            for (newui::SubView* child : out) {
                surface->removeChild(child);
            }
            for (newui::Component* component : outComponents) {
                surface->removeComponent(component);
            }
            for (newui::Component* component : inComponents) {
                surface->addComponent(component);
            }
            for (newui::SubView* child : in) {
                surface->addChild(child);
            }
            workspace_->setCanvasFrameSize(frameSize);
            workspace_->frameProxy()->updateLayout();
            documentSettings_->setTitle(title);
            viewDesignerModel_->refresh();
            showIdleSelection();
            markDirty();
            rootView()->markDirty();
        };

        // The applied text is what the next save keeps comments and layout from (textBase_).
        const std::string oldBase = textBase_;
        newui::UndoableAction action;
        action.description = "Edit Source";
        action.doIt = [this, swapIn, incoming, outgoing, incomingComponents, outgoingComponents, newFrameSize, newTitle, text] {
            textBase_ = text;
            swapIn(incoming, outgoing, incomingComponents, outgoingComponents, newFrameSize, newTitle);
        };
        action.undoIt = [this, swapIn, incoming, outgoing, incomingComponents, outgoingComponents, oldFrameSize, oldTitle, oldBase] {
            textBase_ = oldBase;
            swapIn(outgoing, incoming, outgoingComponents, incomingComponents, oldFrameSize, oldTitle);
        };
        std::vector<newui::Component*> kept(incoming.begin(), incoming.end());
        kept.insert(kept.end(), outgoing.begin(), outgoing.end());
        kept.insert(kept.end(), incomingComponents.begin(), incomingComponents.end());
        kept.insert(kept.end(), outgoingComponents.begin(), outgoingComponents.end());
        keepWhileDetached(action, kept);
        undoStack_.push(std::move(action));
        return true;
    }

    bool DesignerView::hasUnappliedSource() const
    {
        return sourceMode_ && workspace_ != nullptr && workspace_->sourceView()->text() != sourceBaseline_;
    }

    void DesignerView::reloadSourceText()
    {
        sourceBaseline_ = documentText();
        workspace_->sourceView()->setText(sourceBaseline_);
        workspace_->sourceView()->setError(std::string());
    }

    void DesignerView::refreshSourceIfUnedited()
    {
        if (sourceMode_ && workspace_ != nullptr && workspace_->sourceView()->text() == sourceBaseline_) {
            reloadSourceText();
        }
    }

    bool DesignerView::setSourceMode(bool source)
    {
        if (workspace_ == nullptr || source == sourceMode_) {
            return true;
        }
        SourceView* sourceView = workspace_->sourceView();
        if (source) {
            reloadSourceText();
            sourceMode_ = true;
            refreshUndoRedoButtons();
            workspace_->showMode(Workspace::kSourceModeSegment);
            rootView()->markDirty();
            notifyStateChanged();
            return true;
        }

        const std::string text = sourceView->text();
        if (text != sourceBaseline_) {
            std::string error;
            if (!applyDocumentText(text, &error)) {
                sourceView->setError(error);
                workspace_->showMode(Workspace::kSourceModeSegment);   // the switch stays on Source
                rootView()->markDirty();
                return false;
            }
        }
        sourceView->setError(std::string());
        sourceMode_ = false;
        refreshUndoRedoButtons();
        workspace_->showMode(Workspace::kDesignModeSegment);
        rootView()->markDirty();
        notifyStateChanged();
        return true;
    }

    newui::SyncReturn DesignerView::handleModeChanged(newui::SegmentedControl& sender)
    {
        if (changingMode_) {
            return newui::SyncReturn::Handled;   // showMode() moving the switch back
        }
        changingMode_ = true;
        setSourceMode(sender.selectedIndex() == Workspace::kSourceModeSegment);
        changingMode_ = false;
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn DesignerView::handleNewClicked(newui::Control& /*sender*/)
    {
        if (workspace_ == nullptr || workspace_->rootViewProxy() == nullptr) {
            return newui::SyncReturn::Ignored;
        }
        if (!documentController_->confirmDiscardChanges(*document_)) {
            return newui::SyncReturn::Handled;  // user cancelled - keep the open document
        }
        clearDocument(/*resetDocument=*/true);
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn DesignerView::handleTextDragOver(newui::DropTarget& /*sender*/, const std::u16string& text,
        const newui::Point& localPt, newui::DropEffect& effect)
    {
        newui::Point rootLocalPt = workspace_->rootViewProxy()->localToRoot(localPt);
        if (!hoverToolboxEntryAt(newui::toWideString(text), rootLocalPt)) {
            effect = newui::DropEffect::None;  // foreign text / off the surface: "not allowed" cursor
        }
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn DesignerView::handleDragLeave(newui::DropTarget& /*sender*/)
    {
        endToolboxHover();
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn DesignerView::handleTextDroppedAt(newui::DropTarget& /*sender*/, const std::u16string& text,
        const newui::Point& localPt)
    {
        newui::Point rootLocalPt = workspace_->rootViewProxy()->localToRoot(localPt);
        return dropToolboxEntryAt(newui::toWideString(text), rootLocalPt) ? newui::SyncReturn::Handled : newui::SyncReturn::Ignored;
    }

    std::optional<DesignerView::ToolboxPlacement> DesignerView::toolboxPlacementAt(
        const newui::Point& rootLocalPt, newui::SubView* ghost, const newui::Size& size) const
    {
        newui::SubView* target = findReparentTargetAt(rootLocalPt, nullptr);
        if (target == nullptr) {
            return std::nullopt;  // off the design surface
        }

        // Top-left at the point, in the target's own local space, at the size the control is created at.
        newui::Point targetOrigin = SelectionOverlay::boundsInRootView(target).pos();
        ToolboxPlacement placement;
        placement.target = target;
        placement.dropBounds = newui::Rect(rootLocalPt.x - targetOrigin.x, rootLocalPt.y - targetOrigin.y,
            size.width, size.height);

        // What the target's own layout policy would do with it - the same zero-delta resolve()
        // buildReparentAction() uses for a canvas drag into a container.
        placement.ctx.view = ghost;
        placement.ctx.parent = target;
        placement.ctx.startBounds = placement.dropBounds;
        placement.ctx.startPt = rootLocalPt;
        placement.ctx.currentPt = rootLocalPt;
        placement.policy = &policyFor(target->layout());
        placement.result = placement.policy->resolve(placement.ctx);
        return placement;
    }

    bool DesignerView::hoverToolboxEntryAt(const std::wstring& payload, const newui::Point& rootLocalPt)
    {
        if (workspace_ == nullptr || sourceMode_ || !Toolbox::isDragPayload(payload)) {
            endToolboxHover();
            return false;
        }
        if (Toolbox::isComponentPayload(payload)) {
            endToolboxHover();   // lands in the tray, not at the cursor: no ghost
            return true;
        }
        if (hoverGhost_ == nullptr) {
            hoverGhost_ = createOwned<newui::SubView>();
        }
        if (hoverPayload_ != payload) {
            // Measured on a throwaway instance, so the ghost matches what the drop creates.
            hoverPayload_ = payload;
            hoverSize_ = newui::Size(Workspace::newControlDefaultWidth(), Workspace::kNewControlDefaultHeight);
            if (newui::SubView* sample = Toolbox::createFromDragPayload(payload)) {
                hoverSize_ = Workspace::newControlSize(sample);
                sample->free();
            }
        }
        std::optional<ToolboxPlacement> placement = toolboxPlacementAt(rootLocalPt, hoverGhost_, hoverSize_);
        if (!placement.has_value()) {
            endToolboxHover();
            return false;
        }

        std::optional<newui::Rect> ghostRootRect;
        if (placement->policy->kind() == GeometryEditKind::FreePosition) {
            newui::Point targetOrigin = SelectionOverlay::boundsInRootView(placement->target).pos();
            const newui::Rect& proposed = placement->result.proposedBounds;
            ghostRootRect = newui::Rect(targetOrigin.x + proposed.left(), targetOrigin.y + proposed.top(),
                proposed.size().width, proposed.size().height);
        }

        // DragOver also fires on a timer while the mouse is still - only repaint when what the
        // overlay would draw actually changed (target, ghost, or the flex/grid insertion result).
        const GeometryEditResult& oldResult = toolboxHover_.placement.result;
        bool changed = !toolboxHover_.active
            || toolboxHover_.placement.target != placement->target
            || toolboxHover_.ghostRootRect != ghostRootRect
            || oldResult.kind != placement->result.kind
            || oldResult.targetSiblingIndex != placement->result.targetSiblingIndex
            || oldResult.targetRow != placement->result.targetRow
            || oldResult.targetColumn != placement->result.targetColumn;

        toolboxHover_.active = true;
        toolboxHover_.placement = *placement;
        toolboxHover_.ghostRootRect = ghostRootRect;
        if (changed) {
            repaintNow();  // the overlay paints these cues - see SelectionOverlay::paint()
        }
        return true;
    }

    void DesignerView::endToolboxHover()
    {
        bool wasActive = toolboxHover_.active;
        toolboxHover_ = ToolboxHover();
        if (hoverGhost_ != nullptr) {
            hoverGhost_->free();
            hoverGhost_ = nullptr;
        }
        if (wasActive) {
            repaintNow();  // so the cues actually disappear, even mid-drag
        }
    }

    void DesignerView::repaintNow()
    {
        newui::RootView* root = rootView();
        if (root == nullptr) {
            return;
        }
        root->repaintNow();
        if (HWND hwnd = newui::win32::toHWND(root->windowHandle())) {
            ::UpdateWindow(hwnd);
        }
    }

    bool DesignerView::dropToolboxEntryAt(const std::wstring& payload, const newui::Point& rootLocalPt)
    {
        endToolboxHover();  // a drop ends the hover - the cues must not linger over the new control
        if (workspace_ == nullptr || document_ == nullptr || sourceMode_) {
            return false;
        }
        if (Toolbox::isComponentPayload(payload)) {
            newui::Component* component = Toolbox::createComponentFromDragPayload(payload);
            addComponent(component);
            return component != nullptr;
        }
        newui::SubView* created = Toolbox::createFromDragPayload(payload);
        if (created == nullptr) {
            return false;
        }
        // Resolved against the real (still unattached) control - the same zero-delta
        // resolve()/commit() pair buildReparentAction() uses for a canvas drag into a container.
        std::optional<ToolboxPlacement> placement = toolboxPlacementAt(rootLocalPt, created, Workspace::newControlSize(created));
        if (!placement.has_value()) {
            created->free();
            return false;
        }

        // Same starting point Workspace's double-click add gives a new control, except positioned
        // at the drop point.
        newui::SubView* target = placement->target;
        created->setDesignTime(true);
        created->setVisible(true);
        created->setBounds(placement->dropBounds);

        const LayoutEditingPolicy& policy = *placement->policy;
        newui::UndoableAction placementAction = policy.commit(placement->ctx, placement->result, placement->result);

        const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(*created));
        newui::UndoableAction action;
        action.description = "Add " + (clazz != nullptr ? clazz->name() : std::string("Control"));
        action.doIt = [this, created, target, doPlacement = placementAction.doIt]() {
            target->addChild(created);  // placement (reorder / anchor params / grid cell) needs it attached
            doPlacement();
            viewDesignerModel_->refresh();
            markDirty();
            rootView()->markDirty();
        };
        action.undoIt = [this, created, target]() {
            target->removeChild(created);
            viewDesignerModel_->refresh();
            markDirty();
            rootView()->markDirty();
        };
        keepWhileDetached(action, { created });
        undoStack_.push(std::move(action));
        return true;
    }

    bool DesignerView::applyBoundsChanges(const std::vector<BoundsChange>& changes, const std::string& description)
    {
        if (changes.empty()) {
            return false;
        }

        auto apply = [this, changes](bool forward) {
            std::vector<newui::View*> parents;
            for (const BoundsChange& change : changes) {
                const newui::Rect& bounds = forward ? change.after : change.before;
                newui::View* parent = change.view->parent();
                if (parent != nullptr && dynamic_cast<newui::AnchorLayout*>(parent->layout()) != nullptr) {
                    applyFreePositionAnchorParams(change.view, bounds);   // the params, not bounds, drive the layout
                } else {
                    change.view->setBounds(bounds);
                }
                if (parent != nullptr && std::find(parents.begin(), parents.end(), parent) == parents.end()) {
                    parents.push_back(parent);
                }
            }
            for (newui::View* parent : parents) {
                parent->updateLayout();
            }
            markDirty();
            rootView()->markDirty();
        };

        newui::UndoableAction action;
        action.description = description;
        action.doIt = [apply]() { apply(true); };
        action.undoIt = [apply]() { apply(false); };
        undoStack_.push(std::move(action));
        return true;
    }

    bool DesignerView::applyOrderChanges(const std::vector<OrderChange>& changes, const std::string& description)
    {
        if (changes.empty()) {
            return false;
        }

        auto apply = [this, changes](bool forward) {
            for (const OrderChange& change : changes) {
                const std::vector<newui::SubView*>& order = forward ? change.after : change.before;
                for (std::size_t i = 0; i < order.size(); ++i) {
                    change.parent->reorderChild(order[i], i);
                }
            }
            viewDesignerModel_->refresh();
            markDirty();
            rootView()->markDirty();
        };

        newui::UndoableAction action;
        action.description = description;
        action.doIt = [apply]() { apply(true); };
        action.undoIt = [apply]() { apply(false); };
        undoStack_.push(std::move(action));
        return true;
    }

    bool DesignerView::canArrange(std::size_t count) const
    {
        if (!canvasShown()) {
            return false;
        }
        std::size_t free = 0;
        for (const newui::SubView* selected : viewDesignerController_->selected()) {
            free += hasFreeGeometry(selected) ? 1 : 0;
        }
        return free >= count;
    }

    bool DesignerView::canReorder() const
    {
        return canvasShown() && !viewDesignerController_->selected().empty();
    }

    bool DesignerView::hasSelection() const
    {
        return canvasShown() && (!viewDesignerController_->selected().empty() || selectedComponent() != nullptr);
    }

    bool DesignerView::reorderSelection(ZOrderOp op)
    {
        const char* description = "Bring Forward";
        switch (op) {
        case ZOrderOp::BringToFront: description = "Bring to Front"; break;
        case ZOrderOp::SendToBack: description = "Send to Back"; break;
        case ZOrderOp::BringForward: description = "Bring Forward"; break;
        case ZOrderOp::SendBackward: description = "Send Backward"; break;
        }
        return applyOrderChanges(computeZOrder(viewDesignerController_->selected(), op), description);
    }

    bool DesignerView::alignSelection(AlignKind kind)
    {
        static const char* const names[] = { "Align Left", "Align Center", "Align Right", "Align Top", "Align Middle", "Align Bottom" };
        return applyBoundsChanges(
            computeAlign(viewDesignerController_->selected(), viewDesignerController_->primary(), kind),
            names[static_cast<int>(kind)]);
    }

    bool DesignerView::distributeSelection(DistributeKind kind)
    {
        return applyBoundsChanges(computeDistribute(viewDesignerController_->selected(), kind),
            kind == DistributeKind::Horizontal ? "Distribute Horizontally" : "Distribute Vertically");
    }

    bool DesignerView::matchSizeSelection(MatchSizeKind kind)
    {
        static const char* const names[] = { "Make Same Width", "Make Same Height", "Make Same Size" };
        return applyBoundsChanges(
            computeMatchSize(viewDesignerController_->selected(), viewDesignerController_->primary(), kind),
            names[static_cast<int>(kind)]);
    }

    newui::SubView* DesignerView::pasteTargetForSelection() const
    {
        newui::SubView* surface = workspace_ != nullptr ? workspace_->rootViewProxy() : nullptr;
        newui::SubView* primary = viewDesignerController_->primary();
        if (primary == nullptr) {
            return surface;
        }
        // The selected container itself, else the nearest container above the selection.
        if (ToolboxRegistry::isContainer(primary)) {
            return primary;
        }
        for (newui::View* ancestor = primary->parent(); ancestor != nullptr; ancestor = ancestor->parent()) {
            auto* sub = dynamic_cast<newui::SubView*>(ancestor);
            if (sub != nullptr && (sub == surface || ToolboxRegistry::isContainer(sub))) {
                return sub;
            }
        }
        return surface;
    }

    bool DesignerView::insertClones(const std::vector<ClonePlan>& plans, const std::string& description, float offset,
                                    const std::map<std::string, newui::Component*>& known,
                                    const std::vector<newui::Component*>& addedComponents)
    {
        newui::RootViewProxy* surface = workspace_->rootViewProxy();
        struct Entry
        {
            newui::SubView* clone;
            newui::SubView* target;
            newui::Rect bounds;      // target-local, already offset
            bool freePosition;
        };
        std::vector<Entry> entries;
        for (const ClonePlan& plan : plans) {
            newui::SubView* clone = DesignerClipboard::create(plan.text, known);
            if (clone == nullptr) {
                continue;
            }
            DesignerClipboard::uniquifyNames(*clone, *rootView());
            newui::Rect bounds = clone->bounds();
            const bool free = policyFor(plan.target, clone).kind() == GeometryEditKind::FreePosition;
            if (free) {
                bounds = newui::Rect(bounds.left() + offset, bounds.top() + offset, bounds.width(), bounds.height());
            }
            entries.push_back({ clone, plan.target, bounds, free });
        }
        if (entries.empty() && addedComponents.empty()) {
            return false;
        }

        std::vector<newui::SubView*> clones;
        for (const Entry& entry : entries) {
            clones.push_back(entry.clone);
        }

        newui::UndoableAction action;
        action.description = description;
        // undoIt() detaches without freeing, so redo re-attaches the very same instances (kept below).
        action.doIt = [this, entries, clones, surface, addedComponents]() {
            for (newui::Component* component : addedComponents) {
                surface->addComponent(component);
            }
            std::vector<newui::SubView*> targets;
            for (const Entry& entry : entries) {
                entry.target->addChild(entry.clone);
                if (entry.freePosition) {
                    if (dynamic_cast<newui::AnchorLayout*>(entry.target->layout()) != nullptr) {
                        applyFreePositionAnchorParams(entry.clone, entry.bounds);
                    } else {
                        entry.clone->setBounds(entry.bounds);
                    }
                }
                if (std::find(targets.begin(), targets.end(), entry.target) == targets.end()) {
                    targets.push_back(entry.target);
                }
            }
            for (newui::SubView* target : targets) {
                syncChildLayoutParams(*target);   // e.g. Anchor params pasted under a FlexLayout
            }
            viewDesignerModel_->refresh();
            if (clones.empty()) {
                selectComponent(addedComponents.front());   // only tray components were pasted
            } else {
                viewDesignerController_->setSelection(clones);
            }
            markDirty();
            rootView()->markDirty();
        };
        action.undoIt = [this, entries, surface, addedComponents]() {
            viewDesignerController_->clearSelection();
            selectComponent(nullptr);
            for (const Entry& entry : entries) {
                entry.target->removeChild(entry.clone);
            }
            for (newui::Component* component : addedComponents) {
                surface->removeComponent(component);
            }
            viewDesignerModel_->refresh();
            markDirty();
            rootView()->markDirty();
        };
        std::vector<newui::Component*> kept(clones.begin(), clones.end());
        kept.insert(kept.end(), addedComponents.begin(), addedComponents.end());
        keepWhileDetached(action, kept);
        undoStack_.push(std::move(action));
        return true;
    }

    bool DesignerView::copySelection()
    {
        if (sourceMode_ && workspace_ != nullptr) {
            return workspace_->sourceView()->textControl()->copy();   // the text, not the design selection
        }
        pasteCount_ = 0;
        const std::vector<std::string> texts = copyTexts();
        return !texts.empty() && DesignerClipboard::copyTextsToClipboard(texts, rootView());
    }

    std::vector<std::string> DesignerView::copyTexts()
    {
        // Tray components the views use go as "@name", with their own text carried along for another document.
        const std::vector<newui::Component*> tray = trayComponents();
        std::vector<std::string> texts;
        for (newui::SubView* view : DesignerClipboard::topLevelOf(viewDesignerController_->selected())) {
            std::string text = DesignerClipboard::serialize(*view, tray);
            if (!text.empty()) {
                texts.push_back(std::move(text));
            }
        }
        if (texts.empty() && selectedComponent() != nullptr) {
            texts.push_back(DesignerClipboard::serializeComponent(*selectedComponent(), tray));   // a tray chip itself
        }
        if (texts.empty()) {
            return texts;
        }
        return DesignerClipboard::withReferencedComponents(std::move(texts), tray);
    }

    bool DesignerView::cutSelection()
    {
        if (sourceMode_ && workspace_ != nullptr) {
            return workspace_->sourceView()->textControl()->cut();
        }
        if (!copySelection()) {
            return false;
        }
        return deleteSelection("Cut");
    }

    bool DesignerView::pasteFromClipboard()
    {
        if (sourceMode_ && workspace_ != nullptr) {
            return workspace_->sourceView()->textControl()->paste();
        }
        bool fromText = false;
        std::vector<std::string> texts = DesignerClipboard::readClipboard(&fromText);
        if (texts.empty()) {
            return false;
        }
        // Text from outside the designer lands exactly where it says - its position may have been
        // edited on purpose. Only the designer's own copies cascade, so repeats don't stack.
        const float offset = fromText ? 0.0f : kPasteOffsetPixels * static_cast<float>(++pasteCount_);
        return pasteSerializedViews(texts, offset);
    }

    bool DesignerView::pasteSerializedViews(const std::vector<std::string>& texts, float offset)
    {
        newui::SubView* target = pasteTargetForSelection();
        if (target == nullptr) {
            return false;
        }
        std::vector<std::string> viewTexts;
        std::vector<std::string> componentTexts;
        for (const std::string& text : texts) {
            (DesignerClipboard::isComponentText(text) ? componentTexts : viewTexts).push_back(text);
        }
        if (!componentTexts.empty() && shape_ != DocumentShape::Frame) {
            componentTexts.clear();   // a View fragment has no tray
        }
        auto referenced = [&texts](const std::string& name, const std::string& self) {
            return std::any_of(texts.begin(), texts.end(), [&](const std::string& text) {
                return &text != &self && DesignerClipboard::refersTo(text, name);
            });
        };

        // Each "@name" the texts use resolves to the document's tray component of that name and class, else to a
        // new one made from its carried text (renamed when the name is taken). A copied chip nothing refers to is
        // always a new copy. Components that refer to others are made after them.
        newui::RootViewProxy* surface = workspace_->rootViewProxy();
        std::map<std::string, newui::Component*> known;
        std::vector<newui::Component*> added;
        std::vector<const std::string*> pending;
        for (const std::string& text : componentTexts) {
            pending.push_back(&text);
        }
        for (bool force = false; !pending.empty();) {
            bool progressed = false;
            for (auto it = pending.begin(); it != pending.end();) {
                const std::string& text = **it;
                const std::string name = DesignerClipboard::nameInText(text);
                const bool used = referenced(name, text);
                newui::Component* existing = used ? surface->findComponent(name) : nullptr;
                const newui::reflection::Class* existingClass =
                    existing != nullptr ? newui::reflection::classinfo(typeid(*existing)) : nullptr;
                if (existingClass != nullptr && existingClass->name() == DesignerClipboard::typeInText(text)) {
                    known[name] = existing;
                    it = pending.erase(it);
                    progressed = true;
                    continue;
                }
                const bool waits = std::any_of(pending.begin(), pending.end(), [&](const std::string* other) {
                    return other != &text && DesignerClipboard::refersTo(text, DesignerClipboard::nameInText(*other));
                });
                if (waits && !force) {
                    ++it;
                    continue;
                }
                newui::Component* made = DesignerClipboard::createComponent(text, known);
                if (made != nullptr) {
                    if (!used || name.empty() || surface->findComponent(name) != nullptr ||
                        std::any_of(added.begin(), added.end(), [&](newui::Component* c) { return c->name() == name; })) {
                        made->setName(freshComponentName(*made));
                    }
                    made->setDesignTime(true);
                    surface->addComponent(made);   // owned before the views read it, so they use it rather than adopt it
                    added.push_back(made);
                    known[name] = made;
                }
                it = pending.erase(it);
                progressed = true;
            }
            force = !progressed;   // a cycle: make the rest anyway
        }
        for (newui::Component* tray : trayComponents()) {
            known.emplace(tray->name(), tray);   // a same-document paste with nothing carried
        }

        std::vector<ClonePlan> plans;
        for (const std::string& text : viewTexts) {
            plans.push_back({ text, target });
        }
        const std::string description = viewTexts.empty() ? (added.size() == 1 ? "Paste Component" : "Paste Components")
                                                           : (viewTexts.size() == 1 ? "Paste Control" : "Paste Controls");
        if (!insertClones(plans, description, offset, known, added)) {
            for (newui::Component* component : added) {
                component->free();
            }
            return false;
        }
        return true;
    }

    bool DesignerView::duplicateSelection()
    {
        const std::vector<newui::Component*> tray = trayComponents();
        std::vector<ClonePlan> plans;
        for (newui::SubView* view : DesignerClipboard::topLevelOf(viewDesignerController_->selected())) {
            auto* parent = dynamic_cast<newui::SubView*>(view->parent());
            if (parent == nullptr) {
                continue;
            }
            std::string text = DesignerClipboard::serialize(*view, tray);
            if (!text.empty()) {
                plans.push_back({ std::move(text), parent });
            }
        }
        // The copies share the tray components the originals use.
        std::map<std::string, newui::Component*> known;
        for (newui::Component* component : tray) {
            known.emplace(component->name(), component);
        }
        return insertClones(plans, plans.size() == 1 ? "Duplicate Control" : "Duplicate Controls", kPasteOffsetPixels, known);
    }

    void DesignerView::beginDragCursor(newui::SubView* view, newui::CursorKind kind)
    {
        // The view's real cursor is a document property the user may have set (Cursor.kind/path) -
        // the drag feedback must not overwrite it for good. The first override moves the real
        // Cursor out; endDragCursors() moves it back.
        if (savedDragCursors_.find(view) == savedDragCursors_.end()) {
            savedDragCursors_.emplace(view, std::move(view->cursor()));
        }
        view->cursor().setCursorKind(kind);
    }

    void DesignerView::endDragCursors()
    {
        for (auto& [view, saved] : savedDragCursors_) {
            view->setCursor(std::move(saved));
        }
        savedDragCursors_.clear();
    }

    void DesignerView::clearDocument(bool resetDocument)
    {
        // The views are about to be deleted - nothing to put back.
        savedDragCursors_.clear();
        abandonMenuEdit();
        newui::RootViewProxy* surface = workspace_->rootViewProxy();

        shape_ = DocumentShape::Frame;   // New and every load start as a Frame; loadFragment() overrides
        legacyController_.reset();
        dropLegacyControllerKey_ = false;
        textBase_.clear();
        viewDesignerController_->clearSelection();

        // removeChild() only detaches - it never deletes (same "raw-
        // pointer ownership handoff" contract View::addChild() itself
        // has, see Toolbox::onEntryActivated's own comment) - copy the
        // list first since removeChild() mutates the live childViews().
        std::vector<newui::SubView*> children = surface->childViews();
        for (newui::SubView* child : children) {
            surface->removeChild(child);
            child->free();
        }
        const std::vector<newui::Component*> owned = surface->components();
        for (newui::Component* component : owned) {
            if (ComponentTray::isTrayComponent(*component)) {
                component->free();
            }
        }

        documentSettings_->setTitle(std::string());
        workspace_->setCanvasFrameSize(newui::Size());  // back to the default blank-document size
        viewDesignerModel_->refresh();
        undoStack_.clear();
        resetNames();
        showIdleSelection();
        refreshUndoRedoButtons();
        if (resetDocument) {
            document_->reset();
        }
        if (sourceMode_) {
            reloadSourceText();
        }
        rootView()->markDirty();
    }

    newui::SyncReturn DesignerView::handleOpenClicked(newui::Control& /*sender*/)
    {
        std::wstring path = showNewuiFileDialog(newui::win32::toHWND(rootView()->windowHandle()), /*forSave=*/false);
        if (path.empty()) {
            return newui::SyncReturn::Ignored;
        }
        // Asked only after a file was actually picked, so cancelling the picker never prompts.
        if (!documentController_->confirmDiscardChanges(*document_)) {
            return newui::SyncReturn::Handled;
        }
        if (!load(path.c_str(), path.size())) {
            logToDebugOut(L"DesignerView: toolbar Open failed");
        }
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn DesignerView::handleSaveClicked(newui::Control& /*sender*/)
    {
        // An already-titled document saves in place; only an untitled one asks for a path.
        if (document_->hasFilePath()) {
            if (!document_->save()) {
                logToDebugOut(L"DesignerView: toolbar Save failed");
            }
            return newui::SyncReturn::Handled;
        }
        std::wstring path = showNewuiFileDialog(newui::win32::toHWND(rootView()->windowHandle()), /*forSave=*/true);
        if (path.empty()) {
            return newui::SyncReturn::Ignored;
        }
        if (!save(path.c_str(), path.size())) {
            logToDebugOut(L"DesignerView: toolbar Save failed");
        }
        return newui::SyncReturn::Handled;
    }

    bool DesignerView::undo()
    {
        if (sourceMode_ && workspace_ != nullptr) {
            // The Source page has its own history; the document's isn't touched while it's showing
            // (an undo there would change a design you can't see).
            const bool did = workspace_->sourceView()->textControl()->undo();
            refreshUndoRedoButtons();
            rootView()->markDirty();
            return did;
        }
        const bool could = undoStack_.canUndo();
        if (could) {
            undoStack_.undo();
            dropDetachedFromSelection();
        }
        refreshUndoRedoButtons();
        refreshSourceIfUnedited();
        if (menuDesigner_ != nullptr) {
            menuDesigner_->refresh();
        }
        rootView()->markDirty();
        return could;
    }

    void DesignerView::dropDetachedFromSelection()
    {
        const newui::View* surface = workspace_->rootViewProxy();
        const std::vector<newui::SubView*>& selected = viewDesignerController_->selected();
        std::vector<newui::SubView*> attached;
        for (newui::SubView* view : selected) {
            const newui::View* up = view;
            while (up != nullptr && up != surface) {
                up = up->parent();
            }
            if (up == surface) {
                attached.push_back(view);
            }
        }
        if (attached.size() != selected.size()) {
            viewDesignerController_->setSelection(std::move(attached));
        }
    }

    void DesignerView::abandonMenuEdit()
    {
        if (menuDesigner_ != nullptr) {
            menuDesigner_->cancelDrag();
            menuDesigner_->cancelEdit();
        }
    }

    namespace
    {
        void reserveViewNames(const newui::View& view, newui::NameManager& names)
        {
            if (!view.name().empty()) {
                names.reserve(view.name());
            }
            for (const newui::SubView* child : view.childViews()) {
                reserveViewNames(*child, names);
            }
        }
    }

    newui::Component* DesignerView::idleSelection() const
    {
        return shape_ == DocumentShape::Frame ? documentSettings_ : nullptr;
    }

    void DesignerView::showIdleSelection()
    {
        if (workspace_ == nullptr || !viewDesignerController_->selected().empty() || selectedComponent() != nullptr) {
            return;
        }
        workspace_->propertiesPane()->setSelection(idleSelection());
    }

    void DesignerView::resetNames()
    {
        newui::RootView* root = rootView();
        if (root == nullptr) {
            return;
        }
        newui::NameManager& names = root->nameManager();
        names.clear();
        reserveViewNames(*root, names);
        reserveMenuItemNames(*root, names);
    }

    bool DesignerView::redo()
    {
        if (sourceMode_ && workspace_ != nullptr) {
            const bool did = workspace_->sourceView()->textControl()->redo();
            refreshUndoRedoButtons();
            rootView()->markDirty();
            return did;
        }
        const bool could = undoStack_.canRedo();
        if (could) {
            undoStack_.redo();
            dropDetachedFromSelection();
        }
        refreshUndoRedoButtons();
        refreshSourceIfUnedited();
        if (menuDesigner_ != nullptr) {
            menuDesigner_->refresh();
        }
        rootView()->markDirty();
        return could;
    }

    newui::SyncReturn DesignerView::handleUndoClicked(newui::Control& /*sender*/)
    {
        undo();
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn DesignerView::handleRedoClicked(newui::Control& /*sender*/)
    {
        redo();
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn DesignerView::handleUndoStackActionPushed(newui::UndoStack& /*sender*/,
        const newui::UndoableAction& /*action*/)
    {
        refreshUndoRedoButtons();
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn DesignerView::handleSourceHistoryChanged(newui::text::TextModel& /*sender*/)
    {
        if (sourceMode_) {
            refreshUndoRedoButtons();
        }
        return newui::SyncReturn::Ignored;
    }

    bool DesignerView::canUndo() const
    {
        return sourceMode_ && workspace_ != nullptr ? workspace_->sourceView()->textControl()->canUndo() : undoStack_.canUndo();
    }

    bool DesignerView::canRedo() const
    {
        return sourceMode_ && workspace_ != nullptr ? workspace_->sourceView()->textControl()->canRedo() : undoStack_.canRedo();
    }

    void DesignerView::refreshUndoRedoButtons()
    {
        if (workspace_ == nullptr) {
            return;
        }
        if (canUndo() != couldUndo_ || canRedo() != couldRedo_) {
            couldUndo_ = canUndo();
            couldRedo_ = canRedo();
            notifyStateChanged();
        }
        if (workspace_->undoButton() != nullptr) {
            workspace_->undoButton()->setEnabled(canUndo());
            workspace_->redoButton()->setEnabled(canRedo());
        }
        if (sourceMode_) {
            const newui::TextControl* text = workspace_->sourceView()->textControl();
            workspace_->undoRedoStatusLabel()->setText(text->canUndo() ? "Undo: Source edit"
                : text->canRedo() ? "Redo: Source edit" : std::string());
            return;
        }
        // Undo takes priority when both exist - matches the toolbar's own
        // left-to-right Undo-then-Redo button order.
        std::string status;
        if (undoStack_.canUndo()) {
            status = "Undo: " + undoStack_.undoDescription();
        } else if (undoStack_.canRedo()) {
            status = "Redo: " + undoStack_.redoDescription();
        }
        workspace_->undoRedoStatusLabel()->setText(status);
    }

    bool DesignerView::load(const wchar_t* filePath, std::size_t filePathLength)
    {
        if (!workspace_ || document_ == nullptr)
        {
            logToDebugOut(L"DesignerView::load: workspace is null (construction must have failed)");
            return false;
        }
        const bool loaded = document_->load(wideToUtf8(copyPath(filePath, filePathLength)));
        // An old-format file: converted once it is open, as an undoable step that leaves it modified.
        if (loaded && legacyController_) {
            const LegacyControllerKey legacy = *legacyController_;
            legacyController_.reset();
            convertLegacyController(legacy);
            verifyControllerBindings();
            setDelegateStatusMessage("Converted from the old controller format; undo to keep it as it was");
        }
        notifyStateChanged();
        return loaded;
    }

    std::wstring DesignerView::currentPath() const
    {
        return document_ != nullptr ? utf8ToWide(document_->filePath()) : std::wstring();
    }

    bool DesignerView::loadFromFile(const std::string& absolutePath)
    {

        const std::string text = readTextFile(absolutePath);
        DocumentShape shape = DocumentShape::Frame;
        std::string shapeError;
        if (!detectShape(text, shape, &shapeError))
        {
            logToDebugOut(L"DesignerView::load: not a recognizable document");
            return false;
        }
        if (shape == DocumentShape::Fragment)
        {
            return loadFragment(text);
        }

        // A failed load never touches its target (missing/empty/unparsable file - see
        // Bundle::loadRootViewFromFile()), but clearDocument() below would already have wiped the
        // open document by then. Load into a throwaway proxy first so a bad file can't do that.
        {
            auto* probe = new newui::RootViewProxy();
            bool readable = newui::Bundle::instance().loadRootViewFromFile(*probe, absolutePath, /*designMode=*/true);
            probe->free();
            if (!readable)
            {
                logToDebugOut(L"DesignerView::load: Bundle::loadRootViewFromFile failed");
                return false;
            }
        }

        // Start from a blank document - the reader below merges into existing children by
        // position instead of replacing them, so anything left from the previous document would
        // survive (extra children, stale properties, old title).
        clearDocument(/*resetDocument=*/false);

        // designMode=true propagates setDesignTime(true) onto freshly-
        // constructed children (reflection.h's TypedClass<T>::read()).
        if (!newui::Bundle::instance().loadRootViewFromFile(*workspace_->rootViewProxy(), absolutePath, /*designMode=*/true))
        {
            logToDebugOut(L"DesignerView::load: Bundle::loadRootViewFromFile failed");
            return false;
        }

        // A real top-level RootView's own saved "bounds" is its own OS
        // window's size - meaningless once rootViewProxy_ is a managed
        // AnchorLayout child of frameProxy_ instead, but loadRootView()
        // just read it as an ordinary property and called setBounds() with
        // it regardless (rootViewProxy_'s bounds are no different from any
        // other View property to the reflection read path). SubView::
        // setBounds() only ever re-arranges *its own* children via
        // updateLayout() (subview.cpp) - it never asks its own parent to
        // re-verify its position, the same one-directional mechanism
        // Splitter's own resize cascade relies on, just never in reverse -
        // so nothing corrects this on its own. frameProxy_'s own
        // AnchorLayout is what actually owns rootViewProxy_'s real
        // position/size (its AnchorLayoutParams, set up in Workspace's
        // constructor); re-running it here reasserts that, overriding
        // whatever bogus size the file's own bounds happened to contain.
        // The file's saved rootView size *is* the document's real client size (read onto
        // rootViewProxy() above, before this re-layout overrides it) - size the mock frame
        // around it (plus the mock title bar) instead of leaving it at the fixed default.
        newui::Size clientSize = workspace_->rootViewProxy()->bounds().size();
        bool hasClientSize = clientSize.width > 0.0f && clientSize.height > 0.0f;
        workspace_->setCanvasFrameSize(hasClientSize
            ? newui::Size(clientSize.width, clientSize.height + newui::FrameProxy::kTitleBarHeight)
            : newui::Size());
        workspace_->frameProxy()->updateLayout();

        // The title is a top-level key beside "rootView", which loadRootView() doesn't read.
        documentSettings_->setTitle(newui::Bundle::frameTitleFromText(text));

        // A real top-level RootView's own "visible" flag is never actually
        // exercised (a real OS window's visibility is controlled by
        // ShowWindow, not this field), so it's commonly saved as false -
        // loadRootView() just faithfully applied that onto rootViewProxy_,
        // undoing Workspace's own constructor setVisible(true) call.
        // RootViewProxy is an ordinary child in this pane's paint tree
        // (unlike a real RootView), so an invisible one means
        // paintChildren() skips its whole loaded subtree. Re-assert it here
        // rather than in Bundle::loadRootView() itself, since this is only
        // meaningful for a target standing in for a real top-level window.
        workspace_->rootViewProxy()->setVisible(true);

        finishLoad();
        textBase_ = text;
        LegacyControllerKey legacy;
        if (readLegacyControllerKey(text, legacy)) {
            legacyController_ = legacy;
        }
        verifyControllerBindingsFor(absolutePath);   // Document adopts the path only after this returns

        // Document::load() marks the document clean and adopts the path once this returns true.
        return true;
    }

    bool DesignerView::loadFragment(const std::string& text)
    {
        // Read into a detached view first: a fragment that can't be read changes nothing.
        newui::SubView* fragment = DesignerClipboard::create(text);
        if (fragment == nullptr)
        {
            logToDebugOut(L"DesignerView::load: the fragment's root is not a View the designer can edit");
            return false;
        }

        clearDocument(/*resetDocument=*/false);
        shape_ = DocumentShape::Fragment;

        // The fragment is the document's one top-level view, sitting on the design surface like any
        // other control; its own size (plus a margin, see kFragmentCanvasMargin) sets the canvas.
        const newui::Size canvas = placeFragmentOnCanvas(*fragment);
        workspace_->rootViewProxy()->addChild(fragment);
        const bool hasSize = canvas.width > 0.0f && canvas.height > 0.0f;
        workspace_->setCanvasFrameSize(hasSize
            ? newui::Size(canvas.width, canvas.height + newui::FrameProxy::kTitleBarHeight)
            : newui::Size());
        workspace_->frameProxy()->updateLayout();
        documentSettings_->setTitle(fragment->name());   // shown only: a fragment has no title of its own
        workspace_->rootViewProxy()->setVisible(true);

        finishLoad();
        textBase_ = text;
        return true;
    }

    void DesignerView::finishLoad()
    {
        // Same reasoning as setupUI()'s own markDirty() call - loadRootView()
        // just repopulated rootViewProxy()'s children in place, and nothing
        // in that path asks Windows to actually paint the result.
        rootView()->markDirty();

        // loadRootView() repopulated rootViewProxy()'s children directly,
        // bypassing viewDesignerModel_ entirely (same "View never
        // notifies a Model of structural changes on its own" gap
        // refresh()'s own header comment documents) - Document Outline
        // (and anything else reading viewDesignerModel_) needs this to
        // pick up the freshly loaded tree.
        viewDesignerModel_->refresh();
        showIdleSelection();

        // A freshly loaded document has no undo history of its own - same
        // "New" already does (handleNewClicked()). Without this, a stale
        // Undo/Redo state from before this load (or from editing a
        // previous document without ever clicking New) would carry over.
        viewDesignerController_->clearSelection();
        undoStack_.clear();
        refreshUndoRedoButtons();
        if (sourceMode_) {
            reloadSourceText();
        }
    }

    bool DesignerView::save(const wchar_t* filePath, std::size_t filePathLength)
    {
        if (!workspace_ || document_ == nullptr)
        {
            logToDebugOut(L"DesignerView::save: workspace is null (construction must have failed)");
            return false;
        }
        const bool saved = document_->save(wideToUtf8(copyPath(filePath, filePathLength)));
        notifyStateChanged();   // a Save As changes the path without flipping the modified flag
        return saved;
    }

    bool DesignerView::saveToFile(const std::string& absolutePath)
    {
        // Unapplied Source edits are what's being saved - apply them first, or refuse.
        if (hasUnappliedSource()) {
            std::string error;
            const std::string text = workspace_->sourceView()->text();
            if (!applyDocumentText(text, &error)) {
                workspace_->sourceView()->setError(error);
                return false;
            }
            sourceBaseline_ = text;
        }

        // A Fragment goes back out as the fragment it came in as - one root view - so a program
        // that loads it with Bundle::loadView() still can. If it no longer has exactly one top-level
        // view (one was deleted, or another added) it can't be that, so it is written as a Frame
        // document instead (from a blank base, so none of the old fragment's keys leak in).
        if (shape_ == DocumentShape::Fragment)
        {
            const std::vector<newui::SubView*>& top = workspace_->rootViewProxy()->childViews();
            std::string out;
            if (top.size() == 1)
            {
                out = keepingTextBase(fragmentText(*top.front()));
            }
            else
            {
                logToDebugOut(L"DesignerView::save: fragment no longer has exactly one top-level view; saving as a Frame document");
                out = newui::Bundle::instance().writeRootViewToText(*workspace_->rootViewProxy(), std::string(), /*designMode=*/true);
            }
            std::ofstream file(utf8ToWide(absolutePath), std::ios::binary | std::ios::trunc);
            file << out;
            file.flush();
            if (out.empty() || !file)
            {
                logToDebugOut(L"DesignerView::save: writing the document failed");
                return false;
            }
            if (top.size() != 1)
            {
                shape_ = DocumentShape::Frame;
            }
            textBase_ = out;
            return true;
        }

        // The target's other top-level keys are kept; a Save As to a new file keeps the open document's instead.
        std::string base = readTextFile(absolutePath);
        if (base.empty() && document_ != nullptr && document_->hasFilePath()) {
            base = readTextFile(document_->filePath());
        }
        const std::string out = frameDocumentText(base);
        std::ofstream file(utf8ToWide(absolutePath), std::ios::binary | std::ios::trunc);
        file << out;
        file.flush();
        if (out.empty() || !file)
        {
            logToDebugOut(L"DesignerView::save: writing the document failed");
            return false;
        }
        textBase_ = out;
        return true;  // Document::save() clears the modified flag and adopts the path
    }

    bool DesignerDocument::readFromFile(const std::string& path)
    {
        bool ok = false;
        onReadFile.syncCallFirst(*this, path, ok);
        return ok;
    }

    bool DesignerDocument::writeToFile(const std::string& path)
    {
        bool ok = false;
        onWriteFile.syncCallFirst(*this, path, ok);
        return ok;
    }

    bool DesignerView::execCommand(EditorCommand command, std::uint32_t /*flags*/, const EditorCommandArgs* /*args*/)
    {
        switch (command) {
        case EditorCommand::Copy: return copySelection();
        case EditorCommand::Cut: return cutSelection();
        case EditorCommand::Paste: return pasteFromClipboard();
        case EditorCommand::Undo: return undo();
        case EditorCommand::Redo: return redo();
        default:
            logToDebugOut(L"DesignerView::execCommand: command not handled by the designer");
            return false;
        }
    }
}
