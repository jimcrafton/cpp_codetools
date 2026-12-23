#include "PropertiesGrid.h"
#include "LayoutEditingPolicy.h"
#include "CalloutPlacement.h"
#include "PaintUtils.h"
#include "PickerRow.h"
#include "TextEncoding.h"

#include <newui/application.h>
#include <newui/popuptool.h>
#include <newui/rootview.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>
#include <newui/win32/nativehandles.h>

#include <algorithm>
#include <cmath>
#include <typeindex>

namespace CodeToolsVsix
{
    namespace
    {
        // A dropdown live editor's rect within valueRect: the full cell, or - for an editor that
        // also has a dialog (Color) - stopping short of its "..." button, which stays visible.
        newui::Rect liveDropdownRectFor(const newui::Rect& valueRect, bool hasEllipsisButton)
        {
            if (!hasEllipsisButton) {
                return valueRect;
            }
            newui::Rect ellipsisRect = PropertyItem::ellipsisButtonRectFor(valueRect);
            return newui::Rect(valueRect.left(), valueRect.top(),
                ellipsisRect.left() - valueRect.left() - 4.0f, valueRect.size().height);
        }
    }

    PropertiesGrid::PropertiesGrid()
    {
        setVisible(true);
        vBar()->useFluentStyle(true);
        hBar()->useFluentStyle(true);
        style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBackground));

        treeView_ = new newui::TreeView();
        treeView_->setName("propertiesTreeView");
        treeView_->setVisible(true);
        treeView_->setController(new PropertiesTreeController());
        auto model = std::make_unique<PropertiesModel>();
        model_ = model.get();
        treeView_->setModel(model.release());
        treeView_->onSelectionChanged.add(this, &PropertiesGrid::handleSelectionChanged);
        treeView_->onMouseDown.add(this, &PropertiesGrid::handleTreeMouseDown);
        treeView_->onMouseMove.add(this, &PropertiesGrid::handleTreeMouseMove);
        treeView_->onMouseLeft.add(this, &PropertiesGrid::handleTreeMouseLeft);
        treeView_->onMouseUp.add(this, &PropertiesGrid::handleTreeMouseUp);
        treeView_->onMouseDblClick.add(this, &PropertiesGrid::handleTreeMouseDblClick);
        // The live editor is placed by absolute bounds inside treeView_, so it has to follow the
        // grid's own width changing (the pane's splitter being dragged) as well as the divider.
        onSizeChanged.add(this, &PropertiesGrid::handleSizeChanged);
        treeView_->onSizeChanged.add(this, &PropertiesGrid::handleSizeChanged);

        // ScrollView::addChild() redirects into its own viewport - not a
        // second, separate wrapping layer, same convention Toolbox's own
        // constructor comment documents.
        addChild(treeView_);

        // See handleScrollBarMouseDown()'s own doc comment (PropertiesGrid.h) for why this is
        // needed - vBar()/hBar() are ScrollView's own chrome, siblings of treeView_, so a click on
        // either one never reaches handleTreeMouseDown()/handleSelectionChanged() at all.
        vBar()->onMouseDown.add(this, &PropertiesGrid::handleScrollBarMouseDown);
        hBar()->onMouseDown.add(this, &PropertiesGrid::handleScrollBarMouseDown);
    }

    void PropertiesGrid::beforeDestruction()
    {
        if (newui::RunLoop::current()) {
            newui::RunLoop::current().cancelPosts(this);
        }
        // Our popup subscriptions are already gone (connect()); dismiss() itself needs only the popup.
        if (openTypePicker_ != nullptr) {
            openTypePicker_->dismiss();
            openTypePicker_ = nullptr;
        }
        destroyLiveEditor();
        newui::ScrollView::beforeDestruction();
    }

    void PropertiesGrid::setSelection(newui::Component* selected)
    {
        treeView_->clearSelection();
        destroyLiveEditor();
        model_->setSelection(selected);
    }

    void PropertiesGrid::setFilterText(const std::string& text)
    {
        treeView_->clearSelection();
        destroyLiveEditor();
        model_->setFilter(text);
        resetExpansion();
    }

    bool PropertiesGrid::editProperty(const std::vector<std::string>& propertyNames)
    {
        std::vector<std::size_t> found;
        std::vector<std::size_t> parent;
        for (const std::string& name : propertyNames) {
            std::optional<std::size_t> match;
            const std::size_t count = model_->childCount(parent);
            for (std::size_t i = 0; i < count && !match.has_value(); ++i) {
                std::vector<std::size_t> childPath = parent;
                childPath.push_back(i);
                PropertiesModel::Node node = model_->nodeAt(childPath);
                if (node.property != nullptr && node.kind != PropertiesModel::Kind::SubPropertyEntry
                    && node.property->name() == name) {
                    match = i;
                }
            }
            if (!match.has_value()) {
                break;
            }
            if (!found.empty()) {
                treeView_->controller().setExpanded(found, true);
            }
            found.push_back(*match);
            parent = found;
        }
        if (found.empty()) {
            return false;
        }

        treeView_->setSelectedPath(found);

        // Scroll now rather than waiting for TreeView::paint()'s own request - the live editor
        // below is placed from rectForPath(), which has to see the scrolled position.
        newui::TreeController& controller = treeView_->controller();
        if (std::optional<std::size_t> index = controller.visibleIndexOf(found)) {
            newui::Rect contentRect(0.0f, controller.itemOffset(*index), treeView_->bounds().size().width,
                controller.itemHeight(*index));
            treeView_->onRequestScrollIntoView(*treeView_, contentRect);
        }
        std::optional<newui::Rect> rowRect = treeView_->rectForPath(found);

        PropertiesModel::Node node = model_->nodeAt(found);
        if (node.readOnly || !rowRect.has_value()) {
            treeView_->style().markDirty();
            return true;
        }
        if (node.kind == PropertiesModel::Kind::PropertyGroup) {
            openDialogEditorFor(node, treeView_->localToScreen(PropertyItem::ellipsisButtonRectFor(*rowRect)));
            return true;
        }
        if (node.kind != PropertiesModel::Kind::PropertyLeaf) {
            treeView_->style().markDirty();
            return true;
        }

        auto editor = PropertyEditorRegistry::instance().createEditor(node.property, node.ownerClass, node.ownerInstance);
        if (editor != nullptr && editor->hasDialog() && !editor->hasDropdown()) {
            auto* propsController = dynamic_cast<PropertiesTreeController*>(&treeView_->controller());
            float keyColumnFraction = propsController != nullptr
                ? propsController->keyColumnFraction() : PropertiesTreeController::kDefaultKeyColumnFraction;
            newui::Rect valueRect = PropertyItem::valueRectFor(*rowRect, found, keyColumnFraction);
            openDialogEditorFor(node, treeView_->localToScreen(PropertyItem::ellipsisButtonRectFor(valueRect)));
            return true;
        }
        rebuildLiveEditor();
        // Ready to type over: rebuildLiveEditor() already focused it.
        if (auto* textField = dynamic_cast<newui::TextField*>(liveEditorView_)) {
            textField->controller().selectAll();
        }
        treeView_->style().markDirty();
        return true;
    }

    void PropertiesGrid::setAlphabetical(bool alphabetical)
    {
        treeView_->clearSelection();
        destroyLiveEditor();
        model_->setAlphabetical(alphabetical);
        resetExpansion();
    }

    void PropertiesGrid::resetExpansion()
    {
        // TreeController remembers expansion by index path, which a filter or re-sort just
        // re-pointed at different rows - so it is set afresh rather than trusted. (It has no
        // "collapse everything", so walk the model.)
        newui::TreeController& controller = treeView_->controller();
        const bool filtering = !model_->filter().empty();
        std::vector<std::size_t> path;

        std::function<void(int)> visit = [&](int depth) {
            const std::size_t count = model_->childCount(path);
            const PropertiesModel::Node node = model_->nodeAt(path);
            // The root has no row of its own. A row with nothing under it is still set (closed): the
            // path may have been an open group before this change, and would reappear open if a
            // group ever lands there again.
            if (!path.empty()) {
                controller.setExpanded(path, filtering && count > 0);
            }
            if (count == 0 || depth > 6) {
                return;
            }
            // Filtering opens only the way to what matched: a group that matched by its own name
            // opens one level to show its fields, but its sub-groups stay closed.
            if (filtering && node.showAllChildren) {
                return;
            }
            for (std::size_t i = 0; i < count; ++i) {
                path.push_back(i);
                visit(depth + 1);
                path.pop_back();
            }
        };
        visit(0);
    }

    newui::SyncReturn PropertiesGrid::handleSelectionChanged(newui::TreeView& /*sender*/)
    {
        // Selecting a row no longer activates its editor by itself - only
        // a click that actually lands on the value column does (see
        // activateLiveEditorIfClickedOnValueColumn(), called from
        // handleTreeMouseDown() instead). Still tears down whatever was
        // being edited before, though - a newly selected row should never
        // show a stale previous row's live widget.
        destroyLiveEditor();
        return newui::SyncReturn::Handled;
    }

    void PropertiesGrid::destroyLiveEditor()
    {
        if (liveEditorView_ != nullptr) {
            // Hidden and detached now, freed once the event that ended the edit (often the editor's own
            // Enter/Esc/focus loss) has returned.
            newui::SubView* editorView = liveEditorView_;
            liveEditorView_ = nullptr;
            treeView_->removeChild(editorView);
            retireView(editorView);
            // A real, live-debugged bug otherwise: removeChild() only
            // ever calls updateLayout(), never markDirty()/invalidate()
            // (same "nothing asks Windows to actually repaint" class of
            // bug this project has hit before - DesignerView's own
            // setupUI()/load() need the same explicit call, for the same
            // reason) - Escape/Enter both correctly destroyed the widget
            // internally, but the screen never redrew to show it gone,
            // reading as "the keypress had no effect" even though it did.
            treeView_->style().markDirty();
        }
        liveEditor_.reset();
        liveEditorSubIndex_.reset();
        liveEditorIsParentPicker_ = false;
        liveEditorIsDelegatePicker_ = false;
        liveEditorIsDelegateName_ = false;
        parentPickerCandidates_.clear();
        liveEditorIsComponentPicker_ = false;
        componentPickerCandidates_.clear();

        // An ordinary teardown path (this class is still alive throughout, unlike the destructor
        // - see openTypePicker_'s own comment for why that one needs the extra Connection-removal
        // care this doesn't) - selecting something else, or closing/reloading the document, should
        // close whatever type-swap popup was left open the same way it already discards
        // liveEditor_ itself.
        if (openTypePicker_ != nullptr) {
            openTypePicker_->dismiss();
            openTypePicker_ = nullptr;
        }
    }

    newui::SyncReturn PropertiesGrid::handleTypePickerDismissed(newui::PopupTool& sender)
    {
        if (openTypePicker_ == &sender) {
            openTypePicker_ = nullptr;
        }
        return newui::SyncReturn::Handled;
    }

    void PropertiesGrid::retireView(newui::SubView* view)
    {
        view->setVisible(false);
        if (isDestroying() || !newui::RunLoop::current()) {
            view->free();
            return;
        }
        // Owned meanwhile, so the grid frees it if it goes before the post runs.
        addComponent(view);
        newui::RunLoop::current().post(this, [view] { view->free(); });
    }

    void PropertiesGrid::trackTypePicker(newui::PopupTool* popup)
    {
        openTypePicker_ = popup;
        connect(popup->onDismissed, [this](auto&&... a) { return handleTypePickerDismissed(std::forward<decltype(a)>(a)...); });
        connect(popup->onFreeing(), [this, popup](newui::Component&) {
            if (openTypePicker_ == popup) {
                openTypePicker_ = nullptr;
            }
            return newui::SyncReturn::Handled;
        });
    }

    namespace
    {
        // Everything that reads an edited view's properties and won't notice they changed on its
        // own: the parent's layout (FlexLayout/GridLayout/... read each child's desiredSize(),
        // margins and layout params during arrange() - View::setDesiredSize() itself only stores
        // the value, which is why an edit used to show only after something else, like a window
        // resize, happened to re-arrange), the view's own layout for its children, and a repaint.
        void refreshAfterPropertyChange(newui::SubView* view)
        {
            if (view == nullptr) {
                return;
            }
            view->style().markDirty();
            if (newui::View* parent = view->parent()) {
                parent->updateLayout();
            }
            view->updateLayout();
        }
    }

    void PropertiesGrid::markSelectedViewDirty()
    {
        refreshAfterCommit(model_->selected());
    }

    void PropertiesGrid::refreshAfterCommit(newui::Component* edited)
    {
        refreshAfterPropertyChange(dynamic_cast<newui::SubView*>(edited));
        if (edited != nullptr) {
            onAfterCommit(*this, edited);
        }
    }

    void PropertiesGrid::rebuildLiveEditor()
    {
        destroyLiveEditor();

        std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
        if (!path.has_value()) {
            return;
        }

        PropertiesModel::Node node = model_->nodeAt(*path);
        bool isSubProperty = node.kind == PropertiesModel::Kind::SubPropertyEntry;
        bool isParentPicker = node.kind == PropertiesModel::Kind::ParentPicker;
        bool isComponentPicker = node.kind == PropertiesModel::Kind::ComponentPicker;
        if (node.kind != PropertiesModel::Kind::PropertyLeaf && !isSubProperty && !isParentPicker && !isComponentPicker) {
            return;
        }

        std::optional<newui::Rect> rowRect = treeView_->rectForPath(*path);
        if (!rowRect.has_value()) {
            return;
        }

        auto* propsController = dynamic_cast<PropertiesTreeController*>(&treeView_->controller());
        float keyColumnFraction = propsController != nullptr
            ? propsController->keyColumnFraction() : PropertiesTreeController::kDefaultKeyColumnFraction;
        newui::Rect valueRect = PropertyItem::valueRectFor(*rowRect, *path, keyColumnFraction);

        if (isParentPicker) {
            buildParentPickerLiveEditor(node, valueRect);
            return;
        }
        if (isComponentPicker) {
            buildComponentPickerLiveEditor(node, valueRect);
            return;
        }

        // For a SubPropertyEntry, node.property/ownerClass/ownerInstance
        // already describe the *parent* compound property (e.g.
        // "bounds") - same PropertyEditor either way, just read/written
        // through its subPropertyValueAsString()/
        // setSubPropertyValueFromString(node.subPropertyIndex, ...) below
        // instead of the whole-value valueAsString()/setValueFromString().
        liveEditor_ = PropertyEditorRegistry::instance().createEditor(node.property, node.ownerClass, node.ownerInstance);
        if (liveEditor_ == nullptr) {
            return;
        }
        liveEditor_->setUndoStack(undoStack_);
        liveEditorSubIndex_ = isSubProperty ? std::optional<std::size_t>(node.subPropertyIndex) : std::nullopt;

        // EditStyle::Dialog (Color/Gradient/FilePath) never reaches here at all anymore -
        // activateLiveEditorIfClickedOnValueColumn() routes those straight to
        // openDialogEditorFor() (its own "..." button / handleTreeMouseDblClick()'s double-click)
        // without ever calling this method, so there's nothing to special-case in this function
        // for it - see that method's own comment.

        // "bounds" specifically (see Node::readOnly's own comment, PropertiesModel.h - this row
        // is only ever reachable here at all once that gating has already confirmed the owning
        // View's real parent affords free positioning) - keeps AnchorLayoutParams in sync with
        // whatever bounds() ends up being after this commit (or after an undo/redo of it), the
        // same real trap FreePositionPolicy::commit() already guards against for a canvas drag.
        // model_->selected() is used here rather than node.ownerInstance precisely because this
        // class already knows it's a real newui::SubView* - PropertyEditor/RectPropertyEditor
        // themselves deliberately don't assume that (see setPostCommitSync()'s own comment).
        // Every live-editor commit - and each undo/redo of it, PropertyEditor runs this both ways -
        // ends by refreshing whatever reads the edited view (see refreshAfterPropertyChange()).
        newui::Component* edited = model_->selected();
        auto* editedView = dynamic_cast<newui::SubView*>(edited);
        std::function<void()> boundsSync;
        if (node.property != nullptr && node.property->name() == "bounds") {
            boundsSync = [editedView]() {
                newui::View* parent = editedView != nullptr ? editedView->parent() : nullptr;
                auto* anchorLayout = parent != nullptr ? dynamic_cast<newui::AnchorLayout*>(parent->layout()) : nullptr;
                if (anchorLayout != nullptr) {
                    applyFreePositionAnchorParams(editedView, editedView->bounds());
                    parent->updateLayout();
                }
            };
        }
        liveEditor_->setPostCommitSync([this, edited, boundsSync]() {
            if (boundsSync) {
                boundsSync();
            }
            refreshAfterCommit(edited);
        });

        std::string initialText = isSubProperty
            ? liveEditor_->subPropertyValueAsString(node.subPropertyIndex) : liveEditor_->valueAsString();

        // A SubPropertyEntry is plain text *unless* the editor itself flags this specific
        // sub-index as boolean-shaped (FlagsEnumPropertyEditor's per-bit rows, FontPropertyEditor's
        // bold/italic/underlined/strikeThrough) - those paint a checkbox glyph (PropertyItem::paint(),
        // via subPropertyIsBool()) and need a real Toggle here too, or clicking one would silently
        // swap it for a text field showing "true"/"false" instead of actually toggling.
        bool showsAsToggle = !isSubProperty
            ? node.property->type() == std::type_index(typeid(bool))
            : liveEditor_->subPropertyIsBool(node.subPropertyIndex);
        if (showsAsToggle) {
            auto* toggle = new newui::Toggle();
            toggle->setVisible(true);
            toggle->setChecked(initialText == "true");
            float box = kCheckboxSize;
            toggle->setBounds(newui::Rect(valueRect.left(), valueRect.top() + (valueRect.size().height - box) * 0.5f, box, box));
            toggle->onCheckedChanged.add(this, &PropertiesGrid::handleLiveToggleChanged);
            toggle->onLostFocus.add(this, &PropertiesGrid::handleLiveEditorLostFocus);
            toggle->onKeyDown.add(this, &PropertiesGrid::handleLiveEditorKeyDown);
            treeView_->addChild(toggle);
            liveEditorView_ = toggle;
            focusLiveEditorView();
            return;
        }

        std::vector<std::string> subDropdownValues = isSubProperty
            ? liveEditor_->subPropertyDropdownValues(node.subPropertyIndex) : std::vector<std::string>();
        bool showsAsDropdown = isSubProperty
            ? !subDropdownValues.empty()
            : liveEditor_->hasDropdown();
        if (showsAsDropdown) {
            const std::vector<std::string> dropdownRows = isSubProperty ? subDropdownValues : liveEditor_->dropdownValues();
            // What the dropdown highlights: valueAsString() for every plain dropdown, but a Color's
            // hex text is never a row - it's the matching preset's name, or nothing (custom color).
            if (!isSubProperty) {
                initialText = liveEditor_->dropdownCurrentValue();
            }

            auto* dropdown = new newui::DropDownList();
            dropdown->setVisible(true);
            // Before setModel(): swapping the controller swaps its model too (a fresh controller
            // has none), so a custom one installed afterwards would leave the dropdown empty and
            // its popup unable to open.
            if (!isSubProperty) {
                liveEditor_->customizeDropdown(*dropdown);
            }
            auto dropdownModel = std::make_unique<newui::StringListModel>();
            dropdownModel->items() = dropdownRows;
            dropdown->setModel(dropdownModel.release());

            for (std::size_t i = 0; i < dropdownRows.size(); ++i) {
                if (dropdownRows[i] == initialText) {
                    dropdown->setSelectedIndex(i);
                    break;
                }
            }

            // A dialog-style editor's "..." button stays visible beside the dropdown.
            dropdown->setBounds(liveDropdownRectFor(valueRect, !isSubProperty && liveEditor_->hasDialog()));
            dropdown->onSelectionChanged.add(this, &PropertiesGrid::handleLiveDropdownChanged);
            dropdown->onLostFocus.add(this, &PropertiesGrid::handleLiveEditorLostFocus);
            dropdown->onKeyDown.add(this, &PropertiesGrid::handleLiveEditorKeyDown);
            treeView_->addChild(dropdown);
            liveEditorView_ = dropdown;
            focusLiveEditorView();
            return;
        }

        // EditStyle::None (Int/Float/String today) or a SubPropertyEntry - plain editable text,
        // same fallback PropertyRow::build() used to. Color used to need a special text-offset
        // branch here (its live TextField only covering the text portion of valueRect, leaving
        // its swatch preview to PropertyItem's own inactive painting underneath) - removed, since
        // Color is EditStyle::Dialog now and never reaches this function at all
        // (activateLiveEditorIfClickedOnValueColumn() routes it to openDialogEditorFor() instead).
        auto* textField = new newui::TextField();
        textField->setVisible(true);
        textField->setText(newui::utf8ToUtf16(initialText));
        textField->setBounds(valueRect);
        textField->onLostFocus.add(this, &PropertiesGrid::handleLiveTextCommit);
        textField->onReturnPressed.add(this, &PropertiesGrid::handleLiveTextReturnPressed);
        textField->onKeyDown.add(this, &PropertiesGrid::handleLiveEditorKeyDown);
        treeView_->addChild(textField);
        liveEditorView_ = textField;
        focusLiveEditorView();
    }

    std::optional<newui::Rect> PropertiesGrid::selectedValueRect() const
    {
        std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
        std::optional<newui::Rect> rowRect = path.has_value() ? treeView_->rectForPath(*path) : std::nullopt;
        if (!rowRect.has_value()) {
            return std::nullopt;
        }
        auto* propsController = dynamic_cast<PropertiesTreeController*>(&treeView_->controller());
        float keyColumnFraction = propsController != nullptr
            ? propsController->keyColumnFraction() : PropertiesTreeController::kDefaultKeyColumnFraction;
        return PropertyItem::valueRectFor(*rowRect, *path, keyColumnFraction);
    }

    namespace
    {
    }

    void PropertiesGrid::openDelegatePicker()
    {
        destroyLiveEditor();
        std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
        std::optional<newui::Rect> valueRect = selectedValueRect();
        if (!path.has_value() || !valueRect.has_value()) {
            return;
        }
        PropertiesModel::Node node = model_->nodeAt(*path);
        if (node.kind != PropertiesModel::Kind::DelegateEntry || node.delegate == nullptr) {
            return;
        }

        delegatePickerRows_.clear();
        delegatePickerDescriptors_ = node.delegate->describedListeners(node.ownerInstance);
        for (const std::string& descriptor : delegatePickerDescriptors_) {
            delegatePickerRows_.push_back(kPickerRowMarker + model_->handlerLabel(descriptor));   // "bullet name": the UI font has no check mark
        }
        delegatePickerReuse_.clear();
        onDelegateReuseCandidates.syncCallFirst(*this, static_cast<newui::Component*>(node.ownerInstance),
                                                node.delegate->name(), delegatePickerReuse_);
        if (delegatePickerReuse_.size() > kMaxReuseRows) {
            delegatePickerReuse_.resize(kMaxReuseRows);
        }
        for (const std::string& name : delegatePickerReuse_) {
            delegatePickerRows_.push_back("use " + name);
        }
        delegatePickerRows_.push_back("+ Generate new handler...");

        liveEditorIsDelegatePicker_ = true;
        delegateEditorOwner_ = static_cast<newui::Component*>(node.ownerInstance);
        delegateEditorName_ = node.delegate->name();
        delegatePickerWired_ = delegatePickerDescriptors_.size();

        const newui::Rect anchor = treeView_->localToScreen(PropertyItem::ellipsisButtonRectFor(*valueRect));
        // Posted, never inline: this runs inside the row's mouse-down dispatch, and RootView's mouse-down
        // tail would steal focus straight back from a popup created now (see openDialogEditorFor()).
        auto show = [this, anchor]() {
            showDelegatePickerPopup(anchor);
        };
        if (newui::RunLoop::current()) {
            newui::RunLoop::current().post(this, std::move(show));
        } else {
            show();
        }
    }

    void PropertiesGrid::showDelegatePickerPopup(const newui::Rect& anchorScreenRect)
    {
        // Closed (a row selected, the editor torn down) between the click and this running.
        newui::RootView* rootView = treeView_->rootView();
        if (!liveEditorIsDelegatePicker_ || rootView == nullptr || rootView->windowHandle() == nullptr) {
            return;
        }

        const float width = 232.0f;
        const float height = PickerRow::kTopReserve + PickerRow::kPadding * 2.0f +
            PickerRow::kRowHeight * static_cast<float>(delegatePickerRows_.size());
        const newui::Size popupSize(width, height);
        const CalloutPlacement placement = placeCallout(anchorScreenRect, popupSize, designerWindowScreenRect(treeView_));

        auto* popup = new newui::CalloutTool(rootView->windowHandle(), newui::Application::instance().instanceHandle(),
                                             placement.bounds, "delegatePicker");
        if (!popup->initialize()) {
            popup->free();
            return;
        }
        popup->setTailSide(placement.tailSide);
        popup->setTailPosition(placement.tailPosition);

        // Rows start below the reserved band whichever side the tail is on (the type picker's simplification).
        const newui::Size actual = placement.bounds.size();
        for (std::size_t i = 0; i < delegatePickerRows_.size(); ++i) {
            // Every row does something: a wired handler jumps to its source, "use x" re-points the
            // event at it, "Generate" asks for a name.
            auto* row = new PickerRow(delegatePickerRows_[i]);
            connect(row->onChosen, [this, popup, i](PickerRow&) {
                // Locals first: dismiss() may free the popup, and this closure with it.
                PropertiesGrid* self = this;
                const std::size_t index = i;
                popup->dismiss();
                // After the popup is gone: this runs inside the popup's own click dispatch.
                auto choose = [self, index]() {
                    self->chooseDelegatePickerRow(index);
                };
                if (newui::RunLoop::current()) {
                    newui::RunLoop::current().post(self, std::move(choose));
                } else {
                    choose();
                }
                return newui::SyncReturn::Handled;
            });
            row->setBounds(newui::Rect(PickerRow::kPadding, PickerRow::kTopReserve + PickerRow::kPadding + PickerRow::kRowHeight * static_cast<float>(i),
                                       actual.width - PickerRow::kPadding * 2.0f, PickerRow::kRowHeight - 2.0f));
            popup->addChild(row);
        }

        popup->present();
        trackTypePicker(popup);
    }

    void PropertiesGrid::chooseDelegatePickerRow(std::size_t index)
    {
        if (!liveEditorIsDelegatePicker_) {
            return;
        }
        newui::Component* owner = delegateEditorOwner_;
        const std::string delegateName = delegateEditorName_;
        if (index < delegatePickerWired_) {
            const std::string descriptor = delegatePickerDescriptors_[index];
            destroyLiveEditor();
            if (owner != nullptr) {
                onDelegateJump(*this, owner, delegateName, descriptor);
            }
        } else if (index < delegatePickerWired_ + delegatePickerReuse_.size()) {
            const std::string handler = delegatePickerReuse_[index - delegatePickerWired_];
            destroyLiveEditor();
            if (owner != nullptr) {
                onDelegateReuse(*this, owner, delegateName, handler);
            }
        } else {
            openDelegateNameEditor();
            return;
        }
        if (newui::RootView* root = treeView_->rootView()) {
            root->repaintNow();
        }
    }

    std::vector<DelegateChip> PropertiesGrid::selectedDelegateChips() const
    {
        std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
        std::optional<newui::Rect> valueRect = selectedValueRect();
        if (!path.has_value() || !valueRect.has_value()) {
            return {};
        }
        const PropertiesModel::Node node = model_->nodeAt(*path);
        if (node.kind != PropertiesModel::Kind::DelegateEntry || node.delegate == nullptr) {
            return {};
        }
        return DelegateChips::layout(model_->delegateChipLabels(node), PropertyItem::delegateChipAreaFor(*valueRect));
    }

    bool PropertiesGrid::clickDelegateChip(const newui::Point& point)
    {
        std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
        if (!path.has_value()) {
            return false;
        }
        const PropertiesModel::Node node = model_->nodeAt(*path);
        if (node.kind != PropertiesModel::Kind::DelegateEntry || node.delegate == nullptr) {
            return false;
        }
        const std::optional<DelegateChipHit> hit = DelegateChips::hitTest(selectedDelegateChips(), point);
        if (!hit) {
            return false;
        }
        const std::vector<std::string> descriptors = node.delegate->describedListeners(node.ownerInstance);
        if (hit->index >= descriptors.size()) {
            return false;
        }
        auto* owner = static_cast<newui::Component*>(node.ownerInstance);
        if (hit->remove) {
            onDelegateRemove(*this, owner, node.delegate->name(), descriptors[hit->index]);
        } else {
            onDelegateJump(*this, owner, node.delegate->name(), descriptors[hit->index]);
        }
        return true;
    }

    bool PropertiesGrid::updateDelegateChipTooltip(const newui::Point& point)
    {
        newui::RootView* root = treeView_->rootView();
        std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
        if (root == nullptr || root->windowHandle() == nullptr || !path.has_value()) {
            chipTooltip_.hide();
            return false;
        }
        const PropertiesModel::Node node = model_->nodeAt(*path);
        if (node.kind != PropertiesModel::Kind::DelegateEntry || node.delegate == nullptr) {
            chipTooltip_.hide();
            return false;
        }
        const std::optional<DelegateChipHit> hit = DelegateChips::hitTest(selectedDelegateChips(), point);
        const std::vector<std::string> labels = model_->delegateChipLabels(node);
        if (!hit || hit->index >= labels.size()) {
            chipTooltip_.hide();
            return false;
        }
        const std::string text = hit->remove ? "Unwire " + labels[hit->index] : labels[hit->index] + "\nClick to jump to the handler";
        const newui::Rect screen = treeView_->localToScreen(newui::Rect(point.x, point.y, 0.0f, 0.0f));
        chipTooltip_.show(newui::win32::toHWND(root->windowHandle()), static_cast<long>(screen.left()) + 12, static_cast<long>(screen.top()) + 20,
                          utf8ToWide(text));
        return true;
    }

    std::string PropertiesGrid::uniqueHandlerName(const std::string& wanted, const std::vector<std::string>& taken)
    {
        std::string name = wanted;
        for (std::size_t n = 2; !name.empty() && std::find(taken.begin(), taken.end(), name) != taken.end(); ++n) {
            name = wanted + std::to_string(n);
        }
        return name;
    }

    void PropertiesGrid::openDelegateNameEditor()
    {
        newui::Component* owner = delegateEditorOwner_;
        const std::string delegateName = delegateEditorName_;
        std::optional<newui::Rect> valueRect = selectedValueRect();
        destroyLiveEditor();
        if (!valueRect.has_value() || owner == nullptr) {
            return;
        }

        auto* textField = new newui::TextField();
        textField->setVisible(true);
        // The default name, unless the event already has a handler of that name - then a field that
        // looks exactly like the cell is no use, so suggest the next free one.
        std::vector<std::string> taken;
        for (std::size_t i = 0; i < delegatePickerWired_ && i < delegatePickerRows_.size(); ++i) {
            taken.push_back(delegatePickerRows_[i].substr(kPickerRowMarker.size()));
        }
        // A new handler can't share a name with a method the controller already has.
        taken.insert(taken.end(), delegatePickerReuse_.begin(), delegatePickerReuse_.end());
        std::string defaultName;
        onDelegateDefaultName.syncCallFirst(*this, owner, delegateName, defaultName);
        const std::string suggested = uniqueHandlerName(defaultName, taken);
        textField->setText(newui::utf8ToUtf16(suggested));
        textField->setBounds(*valueRect);
        textField->onReturnPressed.add([this](newui::TextField& sender) {
            commitDelegateName(newui::utf16ToUtf8(sender.text()));
            return newui::SyncReturn::Handled;
        });
        textField->onKeyDown.add(this, &PropertiesGrid::handleLiveEditorKeyDown);
        treeView_->addChild(textField);
        liveEditorView_ = textField;
        liveEditorIsDelegateName_ = true;
        delegateEditorOwner_ = owner;
        delegateEditorName_ = delegateName;
        focusLiveEditorView();
        textField->controller().selectAll();
        treeView_->style().markDirty();
        onDelegateHint(*this, "Type a name for the " + delegateName + " handler and press Enter (Esc cancels)");
        // Created from a posted task (the popup has just closed), not inside a mouse-down, so nothing
        // else schedules the paint that would show it.
        if (newui::RootView* root = treeView_->rootView()) {
            root->repaintNow();
        }
    }

    void PropertiesGrid::commitDelegateName(const std::string& name)
    {
        if (!liveEditorIsDelegateName_) {
            return;
        }
        newui::Component* owner = delegateEditorOwner_;
        const std::string delegateName = delegateEditorName_;
        const std::size_t first = name.find_first_not_of(" \t");
        const std::size_t last = name.find_last_not_of(" \t");
        const std::string trimmed = first == std::string::npos ? std::string() : name.substr(first, last - first + 1);
        destroyLiveEditor();
        if (owner != nullptr) {
            onDelegateWire(*this, owner, delegateName, trimmed);
        }
        if (newui::RootView* root = treeView_->rootView()) {
            root->repaintNow();
        }
    }

    void PropertiesGrid::buildParentPickerLiveEditor(const PropertiesModel::Node& node, const newui::Rect& valueRect)
    {
        auto* view = static_cast<newui::SubView*>(node.ownerInstance);
        if (view == nullptr || onParentCandidates.empty()) {
            return;
        }
        ParentCandidates candidates;
        onParentCandidates.syncCallFirst(*this, view, candidates);

        auto parentRows = std::make_unique<newui::StringListModel>();
        parentPickerCandidates_.clear();
        for (const auto& [candidate, label] : candidates) {
            parentRows->items().push_back(label);
            parentPickerCandidates_.push_back(candidate);
        }

        auto* dropdown = new newui::DropDownList();
        dropdown->setVisible(true);
        dropdown->setModel(parentRows.release());

        newui::View* currentParent = view->parent();
        for (std::size_t i = 0; i < parentPickerCandidates_.size(); ++i) {
            if (parentPickerCandidates_[i] == currentParent) {
                dropdown->setSelectedIndex(i);
                break;
            }
        }

        dropdown->setBounds(valueRect);
        dropdown->onSelectionChanged.add(this, &PropertiesGrid::handleLiveDropdownChanged);
        dropdown->onLostFocus.add(this, &PropertiesGrid::handleLiveEditorLostFocus);
        dropdown->onKeyDown.add(this, &PropertiesGrid::handleLiveEditorKeyDown);
        treeView_->addChild(dropdown);
        liveEditorView_ = dropdown;
        liveEditorIsParentPicker_ = true;
        focusLiveEditorView();
    }

    void PropertiesGrid::buildComponentPickerLiveEditor(const PropertiesModel::Node& node, const newui::Rect& valueRect)
    {
        newui::Component* owner = PropertiesModel::pickerOwner(node);
        if (owner == nullptr || node.readOnly || onComponentCandidates.empty()) {
            return;
        }
        ComponentCandidates candidates;
        onComponentCandidates.syncCallFirst(*this, owner, node.property, candidates);
        if (candidates.empty()) {
            return;
        }

        auto* rows = new newui::StringListModel();
        for (const ComponentCandidate& candidate : candidates) {
            rows->items().push_back(candidate.label);
        }
        componentPickerCandidates_ = std::move(candidates);

        auto* dropdown = new newui::DropDownList();
        dropdown->setVisible(true);
        dropdown->setModel(rows);
        dropdown->setSelectedIndex(0);   // the current one comes first
        dropdown->setBounds(valueRect);
        dropdown->onSelectionChanged.add(this, &PropertiesGrid::handleLiveDropdownChanged);
        dropdown->onLostFocus.add(this, &PropertiesGrid::handleLiveEditorLostFocus);
        dropdown->onKeyDown.add(this, &PropertiesGrid::handleLiveEditorKeyDown);
        treeView_->addChild(dropdown);
        liveEditorView_ = dropdown;
        liveEditorIsComponentPicker_ = true;
        focusLiveEditorView();
    }

    void PropertiesGrid::focusLiveEditorView()
    {
        // See this method's own declaration comment (PropertiesGrid.h) for
        // why this is needed at all. treeView_->rootView() is null in
        // tests that construct a bare PropertiesGrid with no real RootView
        // above it - a no-op there, same as every other rootView()-
        // dependent call elsewhere in this codebase.
        if (newui::RootView* rootView = treeView_->rootView()) {
            rootView->setFocusedSubView(liveEditorView_);
        }
    }

    void PropertiesGrid::activateLiveEditorIfClickedOnValueColumn(const newui::Point& pt)
    {
        // Runs after TreeView's own internal mouse-down handler (its own
        // constructor registers it before PropertiesGrid ever subscribes
        // its own handleTreeMouseDown() - see this class's own header
        // comment) already updated selectedPath() for this same click.
        std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
        if (!path.has_value()) {
            return;
        }

        PropertiesModel::Node node = model_->nodeAt(*path);
        if (node.kind == PropertiesModel::Kind::DelegateEntry) {
            // A chip's label jumps to the handler, its "x" unwires it; the "..." button opens the
            // handler picker; the rest of the cell is left to double-click.
            if (clickDelegateChip(pt)) {
                return;
            }
            if (std::optional<newui::Rect> valueRect = selectedValueRect()) {
                if (PropertyItem::ellipsisButtonRectFor(*valueRect).contains(pt)) {
                    openDelegatePicker();
                } else if (node.delegate != nullptr && PropertyItem::wireButtonRectFor(*valueRect).contains(pt)) {
                    // Only drawn on a row with no listeners; same as a double-click on it.
                    const std::vector<std::string> listeners = node.delegate->describedListeners(node.ownerInstance);
                    if (listeners.empty()) {
                        onDelegateActivated(*this, static_cast<newui::Component*>(node.ownerInstance), node.delegate->name(),
                                            listeners);
                    }
                }
            }
            return;
        }
        if (node.readOnly) {
            return;
        }

        std::optional<newui::Rect> rowRect = treeView_->rectForPath(*path);
        if (!rowRect.has_value()) {
            return;
        }

        // A Layout/ViewStyle-shaped PropertyGroup header row (see PropertiesModel::
        // classifyProperty()'s own comment) - the only PropertyGroup kind with its own
        // registered Dialog editor. Its own "..." button (right edge of the full-width header
        // row - see PropertyItem's own group-header paint()) opens the type-swap popup; a click
        // anywhere else on the row just expands/collapses, exactly as before (TreeView's own
        // internal mouse-down handler, registered before this one, already did that for this same
        // click - nothing further to do here for it).
        if (node.kind == PropertiesModel::Kind::PropertyGroup) {
            newui::Rect ellipsisRect = PropertyItem::ellipsisButtonRectFor(*rowRect);
            if (ellipsisRect.contains(pt)) {
                openDialogEditorFor(node, treeView_->localToScreen(ellipsisRect));
            }
            return;
        }

        bool isEditable = (node.kind == PropertiesModel::Kind::PropertyLeaf
            || node.kind == PropertiesModel::Kind::SubPropertyEntry
            || node.kind == PropertiesModel::Kind::ParentPicker
            || node.kind == PropertiesModel::Kind::ComponentPicker);
        if (!isEditable) {
            return;
        }

        auto* propsController = dynamic_cast<PropertiesTreeController*>(&treeView_->controller());
        float keyColumnFraction = propsController != nullptr
            ? propsController->keyColumnFraction() : PropertiesTreeController::kDefaultKeyColumnFraction;
        newui::Rect valueRect = PropertyItem::valueRectFor(*rowRect, *path, keyColumnFraction);
        if (!valueRect.contains(pt)) {
            return;
        }

        // A Dialog-style leaf (Color/Gradient/FilePath/...) only opens from its own "..." button
        // now, not a plain click anywhere else in valueRect - see PropertyItem::
        // ellipsisButtonRectFor()'s own comment (PropertyItem.h) for why. SubPropertyEntry/
        // ParentPicker are never Dialog-styled (SubProperties editors, and ParentPicker isn't a
        // real PropertyEditor at all), so this check only ever applies to a PropertyLeaf.
        if (node.kind == PropertiesModel::Kind::PropertyLeaf) {
            auto editor = PropertyEditorRegistry::instance()
                .createEditor(node.property, node.ownerClass, node.ownerInstance);
            if (editor != nullptr && editor->hasDialog()) {
                newui::Rect ellipsisRect = PropertyItem::ellipsisButtonRectFor(valueRect);
                if (ellipsisRect.contains(pt)) {
                    openDialogEditorFor(node, treeView_->localToScreen(ellipsisRect));
                    return;
                }
                // A dialog-only editor (Gradient/FilePath) does nothing on the rest of the cell;
                // one that also has a dropdown (Color) falls through to build it below.
                if (!editor->hasDropdown()) {
                    return;
                }
            }
        }

        rebuildLiveEditor();
    }

    void PropertiesGrid::openDialogEditorFor(const PropertiesModel::Node& node, const newui::Rect& anchorScreenRect)
    {
        destroyLiveEditor();

        std::unique_ptr<PropertyEditor> editor = PropertyEditorRegistry::instance()
            .createEditor(node.property, node.ownerClass, node.ownerInstance);
        if (editor == nullptr || !editor->hasDialog()) {
            return;
        }
        editor->setUndoStack(undoStack_);
        // Needed for the async case (LayoutPropertyEditor/ViewStylePropertyEditor, whose real
        // commit happens later from a popup cell's own click handler, well after editor itself
        // goes out of scope at the end of this method) - harmless no-op timing-wise for a real
        // blocking showModal()/showOpenFile() editor (Color/Gradient/FilePath), which already
        // commits (if at all) before editAsync() returns below.
        // Swapping the Layout must also re-kind every child's LayoutParams to match it (an
        // AnchorLayoutParams left under a FlexLayout is silently ignored) - before the refresh
        // below, so it arranges with the right params. model_->selected() is read when this runs
        // (from the picker popup, later), not captured, so it never dangles.
        const bool swapsLayout = node.property != nullptr && node.property->name() == "layout";
        editor->setPostCommitSync([this, swapsLayout] {
            auto* selectedView = dynamic_cast<newui::SubView*>(model_->selected());
            if (swapsLayout && selectedView != nullptr) {
                syncChildLayoutParams(*selectedView);
            }
            markSelectedViewDirty();
            treeView_->style().markDirty();
        });

        // Deferred via RunLoop::post(), never called inline here - a real, reproduced Win32
        // focus-stealing bug otherwise: this method's own callers (activateLiveEditorIfClicked
        // OnValueColumn()/handleTreeMouseDblClick()) both run from *inside*
        // RootView::mouseDown()/mouseDblClick()'s own dispatch, and that same RootView's
        // WM_LBUTTONDOWN handler (rootview.cpp) unconditionally re-steals OS focus+capture back
        // onto *this* window right after mouseDown() returns - a tail fixup written for the
        // opposite case (a nested popup RootView tearing *itself* down mid-click, e.g.
        // DropDownList's own PopupFrame - see that handler's own comment), which doesn't account
        // for a *new* popup being created and focused mid-dispatch instead. Calling editAsync()
        // synchronously here let that tail fixup steal focus right back before the click even
        // finished, firing WM_KILLFOCUS on the brand-new CalloutTool - PopupTool::
        // dismissOnFocusLost() (the default) then closed it again immediately: "opens for one
        // frame, then instantly closes", confirmed live via testharness.exe. Posting instead runs
        // this once the current mouseDown/mouseDblClick dispatch (tail fixup included) has fully
        // unwound back to the message loop, so nothing is left to steal focus back from the popup
        // once it actually shows. Harmless timing-wise for a blocking editor (Color/Gradient/
        // FilePath's real showModal()/showOpenFile(), reached via the base editAsync() -> edit()
        // wrapper) - opening one tick later than the click that requested it is unobservable.
        // A dialog needs a View to own it - the grid itself when the selection isn't one.
        auto* ownerView = dynamic_cast<newui::View*>(model_->selected());
        newui::View* owner = ownerView != nullptr ? ownerView : static_cast<newui::View*>(treeView_);
        std::shared_ptr<PropertyEditor> sharedEditor = std::move(editor);
        // Posted under this: beforeDestruction()'s cancelPosts() drops it if the grid goes first.
        auto openNow = [this, sharedEditor, owner, anchorScreenRect] {
            newui::PopupTool* popup = sharedEditor->editAsync(owner, anchorScreenRect);
            if (popup != nullptr) {
                // Tracked for lifetime only - the popup commits through its own captured
                // property_/instance_/postCommitSync_ copies (see LayoutPropertyEditor::
                // editAsync()'s own comment), never back through sharedEditor itself.
                trackTypePicker(popup);
            }
            markSelectedViewDirty();
            treeView_->style().markDirty();
        };
        if (newui::RunLoop::current()) {
            newui::RunLoop::current().post(this, std::move(openNow));
        } else {
            openNow();
        }
    }

    newui::SyncReturn PropertiesGrid::handleTreeMouseDblClick(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
        if (!path.has_value()) {
            return newui::SyncReturn::Ignored;
        }

        PropertiesModel::Node node = model_->nodeAt(*path);
        if (node.kind == PropertiesModel::Kind::DelegateEntry) {
            if (node.delegate != nullptr) {
                onDelegateActivated(*this, static_cast<newui::Component*>(node.ownerInstance), node.delegate->name(),
                                    node.delegate->describedListeners(node.ownerInstance));
            }
            return newui::SyncReturn::Handled;
        }
        if (node.readOnly) {
            return newui::SyncReturn::Ignored;
        }

        std::optional<newui::Rect> rowRect = treeView_->rectForPath(*path);
        if (!rowRect.has_value()) {
            return newui::SyncReturn::Ignored;
        }

        // The same ellipsis rect activateLiveEditorIfClickedOnValueColumn() anchors to - a
        // double-click doesn't need to land exactly on it (any point in the row's own value/label
        // area is enough, checked below), but the popup itself should still appear next to the
        // same "..." button regardless of which gesture opened it.
        newui::Rect ellipsisRect;
        if (node.kind == PropertiesModel::Kind::PropertyGroup) {
            // No key/value split on a header row - the whole row is this group's own "value"
            // area, same as its "..." button already treats it (activateLiveEditorIfClicked
            // OnValueColumn() above).
            if (!rowRect->contains(pt)) {
                return newui::SyncReturn::Ignored;
            }
            ellipsisRect = PropertyItem::ellipsisButtonRectFor(*rowRect);
        } else if (node.kind == PropertiesModel::Kind::PropertyLeaf) {
            auto* propsController = dynamic_cast<PropertiesTreeController*>(&treeView_->controller());
            float keyColumnFraction = propsController != nullptr
                ? propsController->keyColumnFraction() : PropertiesTreeController::kDefaultKeyColumnFraction;
            newui::Rect valueRect = PropertyItem::valueRectFor(*rowRect, *path, keyColumnFraction);
            if (!valueRect.contains(pt)) {
                return newui::SyncReturn::Ignored;
            }
            ellipsisRect = PropertyItem::ellipsisButtonRectFor(valueRect);
        } else {
            return newui::SyncReturn::Ignored;
        }

        auto editor = PropertyEditorRegistry::instance()
            .createEditor(node.property, node.ownerClass, node.ownerInstance);
        if (editor == nullptr || !editor->hasDialog()) {
            return newui::SyncReturn::Ignored;
        }

        openDialogEditorFor(node, treeView_->localToScreen(ellipsisRect));
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn PropertiesGrid::handleSizeChanged(newui::View& /*sender*/, const newui::Size& /*newSize*/)
    {
        repositionLiveEditor();
        return newui::SyncReturn::Ignored;  // other listeners (layout, scroll ranges) still run
    }

    void PropertiesGrid::repositionLiveEditor()
    {
        if (liveEditorView_ == nullptr) {
            return;
        }

        std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
        std::optional<newui::Rect> rowRect = path.has_value() ? treeView_->rectForPath(*path) : std::nullopt;
        if (!rowRect.has_value()) {
            return;
        }

        auto* propsController = dynamic_cast<PropertiesTreeController*>(&treeView_->controller());
        float keyColumnFraction = propsController != nullptr
            ? propsController->keyColumnFraction() : PropertiesTreeController::kDefaultKeyColumnFraction;
        newui::Rect valueRect = PropertyItem::valueRectFor(*rowRect, *path, keyColumnFraction);

        if (auto* toggle = dynamic_cast<newui::Toggle*>(liveEditorView_)) {
            float box = kCheckboxSize;
            toggle->setBounds(newui::Rect(valueRect.left(), valueRect.top() + (valueRect.size().height - box) * 0.5f, box, box));
            return;
        }
        if (auto* dropdown = dynamic_cast<newui::DropDownList*>(liveEditorView_)) {
            bool hasEllipsis = liveEditor_ != nullptr && !liveEditorSubIndex_.has_value() && liveEditor_->hasDialog();
            dropdown->setBounds(liveDropdownRectFor(valueRect, hasEllipsis));
            return;
        }
        if (auto* textField = dynamic_cast<newui::TextField*>(liveEditorView_)) {
            // Color's own swatch-offset branch removed here too - see rebuildLiveEditor()'s own
            // comment; Color is EditStyle::Dialog now and never builds a live TextField at all.
            textField->setBounds(valueRect);
        }
    }

    newui::SyncReturn PropertiesGrid::handleLiveTextCommit(newui::View& /*sender*/)
    {
        // Does NOT destroyLiveEditor() - see handleLiveEditorLostFocus()'s
        // own comment for why: this fires for far more than "the user
        // clicked something else in this app" (the only case that should
        // actually close the editor), and destroying it here was a real,
        // live-debugged bug (the editor silently vanishing on every
        // alt-tab away from the app, discovered when Escape/Enter
        // appeared to do nothing - by the time focus came back there was
        // nothing left to act on). handleSelectionChanged() already
        // closes it when a real click lands on a *different* row.
        auto* textField = dynamic_cast<newui::TextField*>(liveEditorView_);
        if (textField != nullptr && liveEditor_ != nullptr) {
            std::string text = newui::utf16ToUtf8(textField->text());
            if (liveEditorSubIndex_.has_value()) {
                liveEditor_->setSubPropertyValueFromString(*liveEditorSubIndex_, text);
            } else {
                liveEditor_->setValueFromString(text);
            }
            markSelectedViewDirty();
            treeView_->style().markDirty();
        }
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn PropertiesGrid::handleLiveTextReturnPressed(newui::TextField& sender)
    {
        // Commits, same as handleLiveTextCommit(), *then* closes the
        // editor - unlike that method, safe to do here: onReturnPressed
        // only ever fires for a real, deliberate Enter keypress
        // (TextField::handleKeyDown()'s own vkReturn special case,
        // controls.cpp), never for the entire window losing OS-level
        // focus (RootView::lostFocus(), e.g. alt-tab) the way
        // View::onLostFocus does - that distinction is exactly why
        // handleLiveTextCommit() itself no longer closes anything.
        newui::SyncReturn result = handleLiveTextCommit(sender);
        destroyLiveEditor();
        return result;
    }

    newui::SyncReturn PropertiesGrid::handleLiveEditorLostFocus(newui::View& /*sender*/)
    {
        // Deliberately a no-op now - see handleLiveTextCommit()'s own
        // comment. View::onLostFocus fires for this widget losing focus
        // to *anything*, including the entire window losing real OS-level
        // focus (RootView::lostFocus(), fired on WM_KILLFOCUS - e.g.
        // alt-tabbing away, unrelated to this app at all), not just a
        // real click on another control within this app - only the
        // latter should ever close a live editor, and there's no way to
        // tell the two apart from this callback alone. Kept (rather than
        // unwired entirely) as the one place to revisit if a real,
        // narrower "did focus move to a different control in this same
        // app" signal is ever added.
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn PropertiesGrid::handleLiveEditorKeyDown(newui::View& /*sender*/, std::uint32_t /*keyMask*/,
        int /*keyCharVal*/, int /*repeatCount*/, std::uint32_t VKeyCode)
    {
        if (VKeyCode != static_cast<std::uint32_t>(newui::vkEscape)) {
            return newui::SyncReturn::Ignored;
        }
        // Discards whatever was typed/toggled/picked - never touches
        // liveEditor_->setValueFromString()/setSubPropertyValueFromString()
        // at all, unlike every commit path above.
        destroyLiveEditor();
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn PropertiesGrid::handleLiveToggleChanged(newui::Toggle& sender)
    {
        // liveEditorSubIndex_ is set when this Toggle is standing in for a boolean-shaped
        // sub-property row (FlagsEnumPropertyEditor's per-bit rows, FontPropertyEditor's
        // bold/italic/underlined/strikeThrough - see rebuildLiveEditor()'s showsAsToggle) rather
        // than a whole-value bool property.
        if (liveEditor_ != nullptr) {
            const char* text = sender.isChecked() ? "true" : "false";
            if (liveEditorSubIndex_.has_value()) {
                liveEditor_->setSubPropertyValueFromString(*liveEditorSubIndex_, text);
            } else {
                liveEditor_->setValueFromString(text);
            }
            markSelectedViewDirty();
            treeView_->style().markDirty();
        }
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn PropertiesGrid::handleLiveDropdownChanged(newui::DropDownList& sender)
    {
        if (!sender.selectedIndex().has_value()) {
            return newui::SyncReturn::Ignored;
        }

        if (liveEditorIsComponentPicker_) {
            std::size_t index = *sender.selectedIndex();
            std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
            if (index == 0 || index >= componentPickerCandidates_.size() || !path.has_value()) {
                return newui::SyncReturn::Ignored;   // 0 is the current one
            }
            PropertiesModel::Node node = model_->nodeAt(*path);
            newui::Component* owner = PropertiesModel::pickerOwner(node);
            if (owner != nullptr && node.property != nullptr) {
                onComponentChangeRequested(*this, owner, node.property, componentPickerCandidates_[index].component);
                treeView_->style().markDirty();
            }
            return newui::SyncReturn::Handled;
        }

        if (liveEditorIsParentPicker_) {
            std::size_t index = *sender.selectedIndex();
            std::optional<std::vector<std::size_t>> path = treeView_->selectedPath();
            if (index >= parentPickerCandidates_.size() || !path.has_value()) {
                return newui::SyncReturn::Ignored;
            }
            auto* view = static_cast<newui::SubView*>(model_->nodeAt(*path).ownerInstance);
            newui::SubView* newParent = parentPickerCandidates_[index];
            if (view != nullptr && newParent != nullptr) {
                onParentChangeRequested(*this, view, newParent);
                treeView_->style().markDirty();
            }
            return newui::SyncReturn::Handled;
        }

        // A plain Dropdown widget otherwise exists either for a whole-value property (e.g. an
        // Enum) or, when liveEditorSubIndex_ is set, a sub-property row whose editor offers a
        // fixed set of choices (FontPropertyEditor's "name" row - see subPropertyDropdownValues()).
        if (liveEditor_ == nullptr) {
            return newui::SyncReturn::Ignored;
        }
        std::any value = sender.model()->value(*sender.selectedIndex());
        if (const std::string* text = std::any_cast<std::string>(&value)) {
            if (liveEditorSubIndex_.has_value()) {
                liveEditor_->setSubPropertyValueFromString(*liveEditorSubIndex_, *text);
            } else {
                liveEditor_->setValueFromString(*text);
            }
            markSelectedViewDirty();
            treeView_->style().markDirty();
        }
        return newui::SyncReturn::Handled;
    }

    float PropertiesGrid::dividerX() const
    {
        auto* propsController = dynamic_cast<PropertiesTreeController*>(&treeView_->controller());
        float fraction = propsController != nullptr
            ? propsController->keyColumnFraction() : PropertiesTreeController::kDefaultKeyColumnFraction;
        newui::Rect clientBounds = treeView_->getClientBounds();
        return clientBounds.left() + clientBounds.size().width * fraction;
    }

    bool PropertiesGrid::isPointNearDivider(const newui::Point& localPt) const
    {
        newui::Rect clientBounds = treeView_->getClientBounds();
        if (clientBounds.size().width <= 0.0f) {
            return false;
        }
        return std::abs(localPt.x - dividerX()) <= kDividerHitSlop;
    }

    newui::SyncReturn PropertiesGrid::handleTreeMouseDown(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        chipTooltip_.hide();
        if (isPointNearDivider(pt)) {
            draggingDivider_ = true;
            return newui::SyncReturn::Handled;
        }
        activateLiveEditorIfClickedOnValueColumn(pt);
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn PropertiesGrid::handleTreeMouseLeft(newui::View& /*sender*/, const newui::Point& /*pt*/,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        chipTooltip_.hide();
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn PropertiesGrid::handleTreeMouseMove(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        if (!draggingDivider_) {
            updateDelegateChipTooltip(pt);
            return newui::SyncReturn::Ignored;
        }

        newui::Rect clientBounds = treeView_->getClientBounds();
        if (clientBounds.size().width <= 0.0f) {
            return newui::SyncReturn::Ignored;
        }

        auto* propsController = dynamic_cast<PropertiesTreeController*>(&treeView_->controller());
        if (propsController == nullptr) {
            return newui::SyncReturn::Ignored;
        }

        float fraction = (pt.x - clientBounds.left()) / clientBounds.size().width;
        propsController->setKeyColumnFraction(fraction);
        // The live editor's own value-column rect depends on
        // keyColumnFraction too - reposition it in place (not
        // rebuildLiveEditor() - see that method's own doc comment for why
        // destroying/recreating it here would silently drop an in-progress
        // edit) so it tracks the divider live during the drag.
        repositionLiveEditor();
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn PropertiesGrid::handleTreeMouseUp(newui::View& /*sender*/, const newui::Point& /*pt*/,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        if (!draggingDivider_) {
            return newui::SyncReturn::Ignored;
        }
        draggingDivider_ = false;
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn PropertiesGrid::handleScrollBarMouseDown(newui::View& /*sender*/, const newui::Point& /*pt*/,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        destroyLiveEditor();
        return newui::SyncReturn::Ignored;
    }
}
