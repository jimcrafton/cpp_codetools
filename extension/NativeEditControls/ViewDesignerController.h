#pragma once

#include <newui/controllers.h>
#include <newui/delegate.h>
#include <newui/subview.h>

#include <unordered_set>
#include <vector>

namespace CodeToolsVsix
{
    // Owns the View Designer's own selection state and the real logic that
    // mutates it in response to input - DesignerView's mouse handling
    // calls selectExclusive()/toggleSelection()/clearSelection() below
    // instead of poking selection state directly, and any UI piece that
    // cares when selection changes (PropertiesGrid today, Document
    // Outline later) subscribes to onSelectionChanged independently,
    // without DesignerView needing to know they exist at all - the
    // coupling problem hard-wiring each consumer into the mouse handler
    // would otherwise create.
    //
    // Its model is the document's ViewDesignerModel (DesignerView::setupUI() sets it). The
    // selection lives here, not in the model: it is an operation on the document, not part of it.
    // A selected view that is freed leaves the selection (onSelectionChanged fires).
    class ViewDesignerController : public newui::Controller
    {
    public:
        typedef newui::Delegate<ViewDesignerController> SelectionChangedDelegate;
        SelectionChangedDelegate onSelectionChanged;

        // Kept in click order, so primary() (selected().back()) is always
        // well-defined - every selected view gets an outline (see
        // SelectionOverlay), only primary() also gets the corner handles
        // and drives the Properties panel's own single "current" display.
        const std::vector<newui::SubView*>& selected() const { return selected_; }
        newui::SubView* primary() const { return selected_.empty() ? nullptr : selected_.back(); }
        bool isSelected(const newui::SubView* view) const;

        // Plain click - replaces the whole selection with just view, or
        // clears it if view is nullptr (an empty-canvas click). Always
        // fires onSelectionChanged, even when the result is unchanged from
        // before - every real caller only ever calls this in direct
        // response to an actual click, never speculatively, so there's no
        // real case where that would be wasteful.
        void selectExclusive(newui::SubView* view);

        // Ctrl+click - adds view if not already selected (becoming the
        // new primary()), removes it otherwise. A no-op (no
        // onSelectionChanged fired either) for a null view - Ctrl+click on
        // empty canvas leaves the existing selection alone, the same
        // convention ListView/TreeView's own kmCtrl handling already
        // follows elsewhere in newui.
        void toggleSelection(newui::SubView* view);

        void clearSelection();

        // Replaces the whole selection with exactly views (order
        // preserved - primary() is views.back(), same convention
        // selectExclusive() already established) - the multi-select
        // analog of selectExclusive() for a caller (Document Outline's
        // own Ctrl+click multi-select) that already knows the full
        // target list rather than one view at a time. Always fires
        // onSelectionChanged, same as every other mutator here - see
        // selectExclusive()'s own comment for why that's safe (real
        // callers only ever call this in direct response to an actual
        // selection change, never speculatively).
        void setSelection(std::vector<newui::SubView*> views);

    private:
        // Subscribes once to view's onFreeing.
        void watch(newui::SubView* view);

        std::vector<newui::SubView*> selected_;
        std::unordered_set<newui::SubView*> watched_;
    };
}
