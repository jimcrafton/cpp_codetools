#include "DocumentOutline.h"
#include "ComponentTray.h"
#include "ToolboxRegistry.h"

#include <newui/cursor.h>
#include <newui/fontmanager.h>
#include <newui/layout.h>
#include <newui/reflection.h>
#include <newui/uicolormanager.h>

#include <set>
#include <typeindex>

namespace CodeToolsVsix
{
    void DocumentOutlineModel::setSource(ViewDesignerModel* source)
    {
        if (source == source_) {
            return;
        }
        sourceChanged_.disconnect();
        sourceFreeing_.disconnect();
        source_ = source;
        if (source_ != nullptr) {
            sourceChanged_ = source_->onChanged.add(this, &DocumentOutlineModel::handleSourceChanged);
            // The designer frees its model before its views, this one's owner among them.
            sourceFreeing_ = source_->onFreeing().add([this](newui::Component&) {
                sourceChanged_.disconnect();
                source_ = nullptr;
                onChanged(*this);
                return newui::SyncReturn::Handled;
            });
        }
        onChanged(*this);
    }

    newui::SyncReturn DocumentOutlineModel::handleSourceChanged(newui::Model& /*sender*/)
    {
        onChanged(*this);
        return newui::SyncReturn::Ignored;
    }

    namespace
    {
        // A view whose own class isn't reflected (e.g. a control's private internal part, like a
        // TabControl's tab buttons) is still a SubView, so label it as one instead of "?".
        std::string outlineTypeName(const newui::SubView& view)
        {
            const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(view));
            return clazz != nullptr ? clazz->name() : std::string("SubView");
        }
    }

    std::vector<newui::Component*> DocumentOutlineModel::trayComponents() const
    {
        if (source_ == nullptr || source_->root() == nullptr) {
            return {};
        }
        return ComponentTray::trayComponentsOf(*source_->root());
    }

    bool DocumentOutlineModel::isComponentsGroup(const std::vector<std::size_t>& path) const
    {
        return path == std::vector<std::size_t>{kComponentsRow} && !trayComponents().empty();
    }

    newui::Component* DocumentOutlineModel::componentAt(const std::vector<std::size_t>& path) const
    {
        if (path.size() != 2 || path[0] != kComponentsRow) {
            return nullptr;
        }
        const std::vector<newui::Component*> components = trayComponents();
        return path[1] < components.size() ? components[path[1]] : nullptr;
    }

    std::optional<std::vector<std::size_t>> DocumentOutlineModel::pathForComponent(const newui::Component* component) const
    {
        const std::vector<newui::Component*> components = trayComponents();
        for (std::size_t i = 0; i < components.size(); ++i) {
            if (components[i] == component) {
                return std::vector<std::size_t>{kComponentsRow, i};
            }
        }
        return std::nullopt;
    }

    std::size_t DocumentOutlineModel::childCount(const std::vector<std::size_t>& path) const
    {
        if (source_ == nullptr) {
            return 0;
        }
        if (path.empty()) {
            return source_->childCount(path) + (trayComponents().empty() ? 0 : 1);
        }
        if (path[0] == kComponentsRow) {
            return path.size() == 1 ? trayComponents().size() : 0;
        }
        return source_->childCount(path);
    }

    std::any DocumentOutlineModel::value(const std::any& key)
    {
        auto path = std::any_cast<std::vector<std::size_t>>(key);
        if (isComponentsGroup(path)) {
            return std::string("Components");
        }
        if (newui::Component* component = componentAt(path)) {
            const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(*component));
            const std::string typeName = clazz != nullptr ? clazz->name() : std::string("Component");
            return component->name().empty() ? typeName : component->name() + " (" + typeName + ")";
        }
        newui::SubView* view = source_ != nullptr ? source_->viewAt(path) : nullptr;
        if (view == nullptr) {
            return std::string();
        }

        std::string name = view->name();
        std::string typeName = outlineTypeName(*view);
        return name.empty() ? typeName : name + " (" + typeName + ")";
    }

    namespace
    {

        // Same priority (disabled beats selected beats normal) items.cpp's
        // own file-local itemTextColor() uses - reimplemented here (not
        // exported from there), same as ToolboxItem's/PropertyItem's own
        // local copies.
        BLRgba32 rowTextColor(const newui::Item& item)
        {
            newui::UIColorRole role = !item.isEnabled() ? newui::UIColorRole::DisabledText
                : item.isSelected() ? newui::UIColorRole::HighlightText
                : newui::UIColorRole::ControlText;
            return newui::UIColorManager::colorFor(role).toBLRgba32();
        }

        // The type suffix's own dimmer shade (Main.dc.html's own
        // ".tree-row .type" color) - same priority as rowTextColor()
        // otherwise, matching PropertyItem.cpp's own dimTextColor().
        BLRgba32 dimTextColor(const newui::Item& item)
        {
            newui::UIColorRole role = !item.isEnabled() ? newui::UIColorRole::DisabledText
                : item.isSelected() ? newui::UIColorRole::HighlightText
                : newui::UIColorRole::DisabledText;
            return newui::UIColorManager::colorFor(role).toBLRgba32();
        }

        double measureTextWidth(BLFont& font, const std::string& text)
        {
            if (text.empty()) {
                return 0.0;
            }
            BLGlyphBuffer glyphBuffer;
            glyphBuffer.set_utf8_text(text.c_str(), text.size());
            font.shape(glyphBuffer);
            BLTextMetrics textMetrics;
            font.get_text_metrics(glyphBuffer, textMetrics);
            return textMetrics.advance.x;
        }

        // Same binary-search-the-longest-fit truncation PropertyItem.cpp's
        // own truncateWithEllipsis() uses - reimplemented here, not
        // exported from there.
        std::string truncateWithEllipsis(BLFont& font, const std::string& text, double maxWidth)
        {
            if (measureTextWidth(font, text) <= maxWidth) {
                return text;
            }

            static const std::string kEllipsis = "...";
            if (measureTextWidth(font, kEllipsis) > maxWidth) {
                return std::string();
            }

            std::size_t lo = 0;
            std::size_t hi = text.size();
            while (lo < hi) {
                std::size_t mid = lo + (hi - lo + 1) / 2;
                std::string candidate = text.substr(0, mid) + kEllipsis;
                if (measureTextWidth(font, candidate) <= maxWidth) {
                    lo = mid;
                } else {
                    hi = mid - 1;
                }
            }
            return text.substr(0, lo) + kEllipsis;
        }

        // Draws text left-aligned/vertically centered in rect, clipped and
        // ellipsis-truncated to fit - same idiom PropertyItem.cpp's own
        // paintText() uses, reimplemented here (not exported from there
        // either). Returns the actual on-screen width consumed, so the
        // caller can place a second run (the type suffix) right after
        // this one - PropertyItem's own version never needed this since
        // its "name (Type)" is always one single string.
        double paintText(BLContext& ctx, const newui::Rect& rect, const std::string& text, BLRgba32 color,
            newui::SystemUIFont fontRole)
        {
            if (text.empty() || rect.size().width <= 0.0f || rect.size().height <= 0.0f) {
                return 0.0;
            }

            newui::Font font = newui::FontManager::getSystemFont(fontRole);
            BLFont* blFont = font.blFont();
            if (blFont == nullptr || !blFont->is_valid()) {
                return 0.0;
            }

            std::string display = truncateWithEllipsis(*blFont, text, rect.size().width);
            if (display.empty()) {
                return 0.0;
            }

            const BLFontMetrics& fontMetrics = blFont->metrics();
            double textHeight = fontMetrics.ascent + fontMetrics.descent;
            double y = rect.top() + (double(rect.size().height) - textHeight) * 0.5 + fontMetrics.ascent;

            ctx.save();
            ctx.clip_to_rect(BLRect(rect.left(), rect.top(), rect.size().width, rect.size().height));
            ctx.set_fill_style(color);
            ctx.fill_utf8_text(BLPoint(rect.left(), y), *blFont, display.c_str(), display.size());
            ctx.restore();

            return measureTextWidth(*blFont, display);
        }

        // Same hand-drawn triangle items.cpp's own file-local
        // paintExpandGlyph() uses - reimplemented here, not exported (same
        // as PropertyItem.cpp's own copy).
        void paintExpandGlyph(BLContext& ctx, double centerX, double centerY, double size, bool expanded, BLRgba32 color)
        {
            double half = size * 0.5;
            BLPath path;
            if (expanded) {
                path.move_to(centerX - half, centerY - half * 0.6);
                path.line_to(centerX + half, centerY - half * 0.6);
                path.line_to(centerX, centerY + half * 0.6);
            } else {
                path.move_to(centerX - half * 0.6, centerY - half);
                path.line_to(centerX - half * 0.6, centerY + half);
                path.line_to(centerX + half * 0.6, centerY);
            }
            path.close();

            ctx.save();
            ctx.set_fill_style(color);
            ctx.fill_path(path);
            ctx.restore();
        }
    }

    void DocumentOutlineItem::paint(BLContext& ctx, const newui::Rect& rect, const std::vector<std::size_t>& path,
        newui::TreeController& controller)
    {
        Item::paint(ctx, rect);

        if (auto* outlineController = dynamic_cast<DocumentOutlineController*>(&controller)) {
            if (auto disposition = outlineController->dispositionFor(path)) {
                switch (*disposition) {
                case DocumentOutlineDropDisposition::Into:
                    ctx.set_stroke_style(kDropTargetColor);
                    ctx.set_stroke_width(1.0);
                    ctx.stroke_rect(BLRect(rect.left(), rect.top(), rect.size().width, rect.size().height));
                    break;
                case DocumentOutlineDropDisposition::Before:
                case DocumentOutlineDropDisposition::After: {
                    // A real insertion line, matching the canvas' own LinearReorderPolicy::
                    // drawCue() styling (2px stroke, rounded end-caps) - drawn at the row's own
                    // top/bottom edge rather than perpendicular to an orientation, since Outline
                    // rows are always stacked vertically regardless of the target Layout's own.
                    double y = *disposition == DocumentOutlineDropDisposition::Before ? rect.top() : rect.bottom();
                    ctx.set_stroke_style(kDropTargetColor);
                    ctx.set_stroke_width(2.0);
                    ctx.stroke_line(rect.left(), y, rect.right(), y);
                    constexpr double kCapRadius = 3.0;
                    ctx.set_fill_style(kDropTargetColor);
                    ctx.fill_circle(rect.left(), y, kCapRadius);
                    ctx.fill_circle(rect.right(), y, kCapRadius);
                    break;
                }
                }
            }
        }

        auto* model = dynamic_cast<DocumentOutlineModel*>(controller.model());
        newui::SubView* view = model != nullptr && model->source() != nullptr ? model->source()->viewAt(path) : nullptr;

        bool hasChildren = model != nullptr && model->hasChildren(path);
        double indent = double(newui::treeDepthOf(path)) * newui::kTreeIndentWidth;
        double glyphCenterX = clientBounds().left() + indent + newui::kTreeGlyphWidth * 0.5;
        double glyphCenterY = clientBounds().top() + clientBounds().size().height * 0.5;
        if (hasChildren) {
            paintExpandGlyph(ctx, glyphCenterX, glyphCenterY, newui::kTreeGlyphWidth * 0.8,
                controller.isExpanded(path), rowTextColor(*this));
        }

        newui::Component* component = view == nullptr && model != nullptr ? model->componentAt(path) : nullptr;
        double textLeft = clientBounds().left() + indent + newui::kTreeGlyphWidth;
        if (view == nullptr && component == nullptr) {
            if (model != nullptr && model->isComponentsGroup(path)) {
                newui::Rect groupRect(float(textLeft), clientBounds().top(),
                    clientBounds().size().width - float(textLeft - clientBounds().left()), clientBounds().size().height);
                paintText(ctx, groupRect, "Components", dimTextColor(*this), newui::SystemUIFont::Message);
            }
            return;
        }

        textLeft += newui::Item::paintItemIcon(ctx, textLeft, glyphCenterY,
            controller.iconFor(path), controller.iconSize(), controller.iconGap());

        newui::Rect textRect(float(textLeft), clientBounds().top(),
            clientBounds().size().width - float(textLeft - clientBounds().left()), clientBounds().size().height);

        std::string name = view != nullptr ? view->name() : component->name();
        if (name.empty()) {
            name = "(unnamed)";
        }
        std::string typeName;
        if (view != nullptr) {
            typeName = outlineTypeName(*view);
        } else {
            const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(*component));
            typeName = clazz != nullptr ? clazz->name() : std::string("Component");
        }

        double nameWidth = paintText(ctx, textRect, name, rowTextColor(*this), newui::SystemUIFont::Message);

        // Matches Main.dc.html's own ".tree-row .type { margin-left: 4px }".
        constexpr double kTypeSuffixMargin = 4.0;
        float typeLeft = float(textRect.left() + nameWidth + kTypeSuffixMargin);
        float typeWidth = textRect.size().width - float(nameWidth + kTypeSuffixMargin);
        if (typeWidth > 0.0f) {
            newui::Rect typeRect(typeLeft, textRect.top(), typeWidth, textRect.size().height);
            paintText(ctx, typeRect, typeName, dimTextColor(*this), newui::SystemUIFont::Status);
        }
    }

    newui::TreeItem* DocumentOutlineController::createItem(const std::vector<std::size_t>& /*path*/)
    {
        return new DocumentOutlineItem();
    }

    std::optional<std::string> DocumentOutlineController::iconFor(const std::vector<std::size_t>& path) const
    {
        const auto* docModel = dynamic_cast<const DocumentOutlineModel*>(model());
        newui::Component* row = docModel != nullptr && docModel->source() != nullptr
            ? static_cast<newui::Component*>(docModel->source()->viewAt(path)) : nullptr;
        if (row == nullptr && docModel != nullptr) {
            row = docModel->componentAt(path);
        }
        if (row == nullptr) {
            return std::nullopt;
        }

        const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(*row));
        if (clazz == nullptr) {
            return std::nullopt;
        }

        const std::string& icon = ToolboxRegistry::iconResourceNameFor(clazz->name());
        return icon.empty() ? std::nullopt : std::optional<std::string>(icon);
    }

    DocumentOutline::DocumentOutline()
    {
        setVisible(true);
        vBar()->useFluentStyle(true);
        hBar()->useFluentStyle(true);
        style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBackground));

        treeView_ = new newui::TreeView();
        treeView_->setName("documentOutlineTreeView");
        treeView_->setVisible(true);
        outlineController_ = new DocumentOutlineController();
        treeView_->setController(outlineController_);   // adopts it
        model_ = new DocumentOutlineModel();
        treeView_->setModel(model_);   // adopts it
        treeView_->onSelectionChanged.add(this, &DocumentOutline::handleTreeSelectionChanged);

        // A second, independent set of listeners alongside TreeView's own private mouse
        // handling (row selection, expand-glyph clicks) - Delegate<> already supports multiple
        // listeners on the same event without interference, the same pattern DesignerView's
        // own CanvasWell-resize + canvas Move drag already establishes on root's onMouseMove/
        // onMouseUp.
        treeView_->onMouseDown.add(this, &DocumentOutline::handleTreeMouseDown);
        treeView_->onMouseMove.add(this, &DocumentOutline::handleTreeMouseMove);
        treeView_->onMouseUp.add(this, &DocumentOutline::handleTreeMouseUp);

        // ScrollView::addChild() redirects into its own viewport - not a
        // second, separate wrapping layer, this *is* DocumentOutline's
        // whole content (same shape as Toolbox's own constructor).
        addChild(treeView_);
    }

    void DocumentOutline::setViewDesignerModel(ViewDesignerModel* model)
    {
        model_->setSource(model);
        // Root's own direct children start expanded - matches
        // Main.dc.html's own outline (fileMenu/textControl_/
        // outlineControl_ visible with no click needed); deeper nesting
        // starts collapsed like any other real tree, same TreeController
        // default every other consumer here gets.
        treeView_->controller().setExpanded({0}, true);
        treeView_->controller().setExpanded({DocumentOutlineModel::kComponentsRow}, true);
    }

    void DocumentOutline::refresh()
    {
        if (model_->source() != nullptr) {
            model_->source()->refresh();
        }
    }

    void DocumentOutline::setSelection(const std::vector<newui::SubView*>& views)
    {
        if (model_->source() == nullptr) {
            return;
        }

        std::set<std::vector<std::size_t>> targetPaths;
        for (newui::SubView* view : views) {
            if (auto path = model_->source()->pathFor(view)) {
                targetPaths.insert(*path);
            }
        }

        if (targetPaths == treeView_->selectedPaths()) {
            // Already in sync - this is what actually breaks the
            // DesignerView <-> Outline notification cycle (see this
            // class's own header comment) - no TreeView mutation means no
            // onSelectionChanged fires, so there's nothing to
            // re-forward.
            return;
        }

        applyingExternalSelection_ = true;
        treeView_->clearSelection();
        for (const auto& path : targetPaths) {
            expandAncestorsOf(path);
            treeView_->addToSelection(path);
        }
        applyingExternalSelection_ = false;
    }

    void DocumentOutline::setSelectedComponent(newui::Component* component)
    {
        std::set<std::vector<std::size_t>> targetPaths;
        if (component != nullptr) {
            if (auto path = model_->pathForComponent(component)) {
                targetPaths.insert(*path);
            }
        }
        if (targetPaths == treeView_->selectedPaths()) {
            return;
        }
        applyingExternalSelection_ = true;
        treeView_->clearSelection();
        for (const auto& path : targetPaths) {
            expandAncestorsOf(path);
            treeView_->addToSelection(path);
        }
        applyingExternalSelection_ = false;
    }

    void DocumentOutline::expandAncestorsOf(const std::vector<std::size_t>& path)
    {
        std::vector<std::size_t> prefix;
        for (std::size_t i = 0; i + 1 < path.size(); ++i) {
            prefix.push_back(path[i]);
            treeView_->controller().setExpanded(prefix, true);
        }
    }

    std::optional<std::vector<std::size_t>> DocumentOutline::rowPathAt(const newui::Point& localPt) const
    {
        newui::TreeController& controller = treeView_->controller();
        std::size_t count = controller.visibleCount();
        for (std::size_t i = 0; i < count; ++i) {
            const std::vector<std::size_t>& path = controller.pathAt(i);
            if (auto rect = treeView_->rectForPath(path)) {
                if (rect->contains(localPt)) {
                    return path;
                }
            }
        }
        return std::nullopt;
    }

    newui::SyncReturn DocumentOutline::handleTreeMouseDown(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        draggedView_ = nullptr;
        dragStarted_ = false;
        if (model_->source() == nullptr) {
            return newui::SyncReturn::Ignored;
        }
        if (auto path = rowPathAt(pt)) {
            draggedView_ = model_->source()->viewAt(*path);
            dragStartPt_ = pt;
        }
        // Never claims the event - TreeView's own row-selection handling (a separate listener
        // on this same onMouseDown) still needs to run regardless.
        return newui::SyncReturn::Ignored;
    }

    std::optional<DocumentOutlineDropTarget> DocumentOutline::dropTargetAt(const newui::Point& localPt) const
    {
        if (draggedView_ == nullptr || model_->source() == nullptr) {
            return std::nullopt;
        }
        auto path = rowPathAt(localPt);
        if (!path) {
            return std::nullopt;
        }
        newui::SubView* hit = model_->source()->viewAt(*path);
        if (hit == nullptr) {
            return std::nullopt;
        }

        // Excludes dropping onto the dragged view itself or into its own subtree - a real
        // structural cycle otherwise (View::setParent() already refuses this too, but this class
        // shouldn't even offer/highlight a gesture it knows is illegal).
        for (newui::View* v = hit; v != nullptr; v = v->parent()) {
            if (v == draggedView_) {
                return std::nullopt;
            }
        }

        auto rect = treeView_->rectForPath(*path);
        if (!rect) {
            return std::nullopt;
        }
        float frac = rect->size().height > 0.0f
            ? float((localPt.y - rect->top()) / rect->size().height) : 0.5f;
        bool hitIsContainer = ToolboxRegistry::isContainer(hit);

        // The design root (path {0}) has no siblings inside this tree at all - Before/After
        // would have nowhere real to land, so it only ever offers Into.
        if (*path == std::vector<std::size_t>{0}) {
            return hitIsContainer
                ? std::optional<DocumentOutlineDropTarget>({*path, DocumentOutlineDropDisposition::Into})
                : std::nullopt;
        }

        if (!hitIsContainer) {
            return DocumentOutlineDropTarget{*path,
                frac < 0.5f ? DocumentOutlineDropDisposition::Before : DocumentOutlineDropDisposition::After};
        }
        if (frac < kEdgeZoneFraction) {
            return DocumentOutlineDropTarget{*path, DocumentOutlineDropDisposition::Before};
        }
        if (frac > 1.0f - kEdgeZoneFraction) {
            return DocumentOutlineDropTarget{*path, DocumentOutlineDropDisposition::After};
        }
        return DocumentOutlineDropTarget{*path, DocumentOutlineDropDisposition::Into};
    }

    newui::SyncReturn DocumentOutline::handleTreeMouseMove(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        if (draggedView_ == nullptr) {
            return newui::SyncReturn::Ignored;
        }
        if (!dragStarted_) {
            newui::Point delta = pt - dragStartPt_;
            if (delta.x * delta.x + delta.y * delta.y < kDragThresholdPixels * kDragThresholdPixels) {
                return newui::SyncReturn::Ignored;
            }
            dragStarted_ = true;
        }

        std::optional<DocumentOutlineDropTarget> target = dropTargetAt(pt);
        outlineController_->setPendingDropTarget(target);

        // Real per-drag cursor feedback - a plain arrow gives no sense a drag is even happening.
        // No (a crossed-out circle) wherever dropTargetAt() found nothing legal to land on (dead
        // space, the dragged view's own subtree), a hand over a container row poised to nest
        // into, up/down resize arrows - the closest stock Win32 shape to "insert vertically" -
        // over a Before/After insertion-line target.
        newui::CursorKind cursorKind = newui::CursorKind::No;
        if (target.has_value()) {
            cursorKind = target->disposition == DocumentOutlineDropDisposition::Into
                ? newui::CursorKind::Hand : newui::CursorKind::SizeNS;
        }
        treeView_->cursor().setCursorKind(cursorKind);

        treeView_->redraw();
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn DocumentOutline::handleTreeMouseUp(newui::View& /*sender*/, const newui::Point& /*pt*/,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        newui::SubView* dragged = draggedView_;
        bool started = dragStarted_;
        draggedView_ = nullptr;
        dragStarted_ = false;

        std::optional<DocumentOutlineDropTarget> target = outlineController_->pendingDropTarget();
        outlineController_->setPendingDropTarget(std::nullopt);
        treeView_->cursor().setCursorKind(newui::CursorKind::Arrow);
        treeView_->redraw();

        if (!started || dragged == nullptr || !target.has_value() || model_->source() == nullptr) {
            return newui::SyncReturn::Ignored;
        }
        newui::SubView* referenceRow = model_->source()->viewAt(target->path);
        if (referenceRow == nullptr) {
            return newui::SyncReturn::Ignored;
        }
        onDropRequested(*this, dragged, referenceRow, target->disposition);
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn DocumentOutline::handleTreeSelectionChanged(newui::TreeView& sender)
    {
        if (applyingExternalSelection_ || model_->source() == nullptr) {
            return newui::SyncReturn::Ignored;
        }

        std::vector<newui::SubView*> views;
        newui::Component* component = nullptr;
        for (const auto& path : sender.selectedPaths()) {
            if (newui::SubView* view = model_->source()->viewAt(path)) {
                views.push_back(view);
            } else if (component == nullptr) {
                component = model_->componentAt(path);
            }
        }
        // A tray component is selected on its own, like a click on its chip.
        if (views.empty() && component != nullptr) {
            onComponentActivated(*this, component);
            return newui::SyncReturn::Ignored;
        }
        onSelectionActivated(*this, views);
        return newui::SyncReturn::Ignored;
    }
}
