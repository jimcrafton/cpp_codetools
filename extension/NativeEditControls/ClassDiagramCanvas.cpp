#include "ClassDiagramCanvas.h"
#include "CppClassEditBackend.h"

#include "InlineEditField.h"
#include "MemberEditMenu.h"
#include "PaintUtils.h"

#include <cpptools_codegen/projectedits.h>

#include <newui/dragndrop.h>
#include <newui/fontmanager.h>
#include <newui/items.h>
#include <newui/keyboard_constants.h>
#include <newui/menus.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>
#include <newui/win32/nativehandles.h>

#include <windows.h>

#include <cmath>
#include <functional>
#include <algorithm>
#include <cctype>

namespace CodeToolsVsix
{
    namespace
    {
        using Box = ClassDiagramModel::Box;
        using Band = ClassDiagramModel::Band;
        using Row = ClassDiagramModel::Row;
        using Edge = ClassDiagramModel::Edge;
        using EdgeStyle = ClassDiagramModel::EdgeStyle;
        using State = ClassDiagramModel::State;
        using newui::UIColorManager;
        using newui::UIColorRole;

        BLRgba32 role(UIColorRole r)
        {
            return UIColorManager::colorFor(r).toBLRgba32();
        }

        BLRgba32 warnColor()
        {
            return UIColorManager::isDarkMode() ? BLRgba32(0xFFE3B341u) : BLRgba32(0xFF9A6700u);
        }

        BLRgba32 toneColor(ExplorerNode::Tone tone)
        {
            switch (tone) {
                case ExplorerNode::Tone::Muted: return role(UIColorRole::DisabledText);
                case ExplorerNode::Tone::Accent: return role(UIColorRole::LinkText);
                case ExplorerNode::Tone::Warn: return warnColor();
                case ExplorerNode::Tone::Template: return BLRgba32(explorerTemplateColor(UIColorManager::isDarkMode()));
                default: return role(UIColorRole::ControlText);
            }
        }

        bool inside(const newui::Rect& r, const newui::Point& p)
        {
            return p.x >= r.left() && p.x < r.right() && p.y >= r.top() && p.y < r.bottom();
        }

        newui::Point centerOf(const newui::Rect& r)
        {
            return newui::Point(r.left() + r.width() * 0.5f, r.top() + r.height() * 0.5f);
        }

        const char* accessLabel(classmodel::Access access)
        {
            return classmodel::accessName(access);
        }

        void text(BLContext& ctx, BLFont* font, double x, double baseline, const std::string& s, BLRgba32 color)
        {
            if (font == nullptr || s.empty()) {
                return;
            }
            ctx.set_fill_style(color);
            ctx.fill_utf8_text(BLPoint(x, baseline), *font, s.c_str(), s.size());
        }

        double baselineIn(BLFont* font, double top, double height)
        {
            if (font == nullptr) {
                return top + height * 0.7;
            }
            const BLFontMetrics& m = font->metrics();
            return top + height * 0.5 + (m.ascent - m.descent) * 0.5;
        }

        std::string fit(BLFont* font, const std::string& s, double room)
        {
            if (font == nullptr || room <= 0.0) {
                return std::string();
            }
            return truncateWithEllipsis(*font, s, room);
        }

        double width(BLFont* font, const std::string& s)
        {
            return font != nullptr ? measureTextWidth(*font, s) : 0.0;
        }

        // Blend2D strokes have no dashes: short segments along the line.
        void strokeLine(BLContext& ctx, const newui::Point& a, const newui::Point& b, bool dashed)
        {
            if (!dashed) {
                ctx.stroke_line(a.x, a.y, b.x, b.y);
                return;
            }
            const double dx = b.x - a.x;
            const double dy = b.y - a.y;
            const double length = std::sqrt(dx * dx + dy * dy);
            if (length < 1.0) {
                return;
            }
            constexpr double kOn = 6.0;
            constexpr double kOff = 4.0;
            for (double at = 0.0; at < length; at += kOn + kOff) {
                const double end = at + kOn < length ? at + kOn : length;
                ctx.stroke_line(a.x + dx * at / length, a.y + dy * at / length, a.x + dx * end / length, a.y + dy * end / length);
            }
        }

        // A head at `tip`, pointing away from `from`: an open arrow, a hollow triangle or a filled diamond.
        enum class Head { Arrow, Triangle, Diamond };
        void drawHead(BLContext& ctx, const newui::Point& tip, const newui::Point& from, Head head, BLRgba32 color, BLRgba32 fill)
        {
            double dx = tip.x - from.x;
            double dy = tip.y - from.y;
            const double length = std::sqrt(dx * dx + dy * dy);
            if (length < 1.0) {
                return;
            }
            dx /= length;
            dy /= length;
            const double nx = -dy;
            const double ny = dx;
            ctx.set_stroke_style(color);
            if (head == Head::Arrow) {
                constexpr double kLength = 9.0;
                constexpr double kHalf = 4.5;
                ctx.stroke_line(tip.x, tip.y, tip.x - dx * kLength + nx * kHalf, tip.y - dy * kLength + ny * kHalf);
                ctx.stroke_line(tip.x, tip.y, tip.x - dx * kLength - nx * kHalf, tip.y - dy * kLength - ny * kHalf);
            } else if (head == Head::Triangle) {
                constexpr double kLength = 12.0;
                constexpr double kHalf = 7.0;
                const BLPoint points[3] = { BLPoint(tip.x, tip.y),
                                            BLPoint(tip.x - dx * kLength + nx * kHalf, tip.y - dy * kLength + ny * kHalf),
                                            BLPoint(tip.x - dx * kLength - nx * kHalf, tip.y - dy * kLength - ny * kHalf) };
                ctx.set_fill_style(fill);
                ctx.fill_polygon(points, 3);
                ctx.stroke_polygon(points, 3);
            } else {
                constexpr double kLength = 14.0;
                constexpr double kHalf = 5.0;
                const BLPoint points[4] = { BLPoint(tip.x, tip.y),
                                            BLPoint(tip.x - dx * kLength * 0.5 + nx * kHalf, tip.y - dy * kLength * 0.5 + ny * kHalf),
                                            BLPoint(tip.x - dx * kLength, tip.y - dy * kLength),
                                            BLPoint(tip.x - dx * kLength * 0.5 - nx * kHalf, tip.y - dy * kLength * 0.5 - ny * kHalf) };
                ctx.set_fill_style(color);
                ctx.fill_polygon(points, 4);
            }
        }

        BLRgba32 edgeColor(EdgeStyle style)
        {
            switch (style) {
                case EdgeStyle::Inherits: return role(UIColorRole::ControlText);
                case EdgeStyle::Owns:
                case EdgeStyle::Shares: return role(UIColorRole::LinkText);
                case EdgeStyle::Unknown: return warnColor();
                default: return role(UIColorRole::DisabledText);
            }
        }

        std::string styleWord(EdgeStyle style)
        {
            switch (style) {
                case EdgeStyle::Inherits: return "inherits";
                case EdgeStyle::Owns: return "owns";
                case EdgeStyle::Shares: return "shares";
                case EdgeStyle::Weak: return "weak";
                case EdgeStyle::Unknown: return "unknown";
                default: return "refers";
            }
        }

        // The box's lines a keyboard walks: the header (npos, npos), then each row of each open band.
        std::vector<std::pair<std::size_t, std::size_t>> linesOf(const Box& box)
        {
            std::vector<std::pair<std::size_t, std::size_t>> lines{ { ClassDiagramCanvas::npos, ClassDiagramCanvas::npos } };
            for (std::size_t b = 0; b < box.bands.size(); ++b) {
                if (box.bands[b].folded) {
                    continue;
                }
                for (std::size_t r = 0; r < box.bands[b].rows.size(); ++r) {
                    lines.emplace_back(b, r);
                }
            }
            return lines;
        }
    }

    ClassDiagramCanvas::ClassDiagramCanvas()
    {
        setName("diagramCanvas");
        setVisible(true);
        setAcceptsFocus(true);
        model_ = createOwned<ClassDiagramModel>();
        connect(model_->onChanged, [this](newui::Model& sender) { return handleModelChanged(sender); });
        onMouseDown.add(this, &ClassDiagramCanvas::handleMouseDown);
        onMouseMove.add(this, &ClassDiagramCanvas::handleMouseMove);
        onMouseUp.add(this, &ClassDiagramCanvas::handleMouseUp);
        onMouseDblClick.add(this, &ClassDiagramCanvas::handleDoubleClick);
        onMouseWheel.add(this, &ClassDiagramCanvas::handleWheel);
        onKeyDown.add(this, &ClassDiagramCanvas::handleKeyDown);
        // The row's problems tip goes when the pointer leaves (it is a topmost window; another tab would keep it up).
        onMouseLeft.add([this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            rowTooltip_.hide();
            return newui::SyncReturn::Ignored;
        });

        // A class dragged from the Symbols view: its qualified name, dropped where its box's corner goes.
        auto target = std::make_unique<newui::DropTarget>();
        target->onTextDragOver.add([this](newui::DropTarget&, const std::u16string& text, const newui::Point&, newui::DropEffect& effect) {
            const classmodel::Type* type = model_->snapshot().findByName(newui::utf16ToUtf8(text));
            if (type == nullptr || model_->document().find(type->id) != nullptr) {
                effect = newui::DropEffect::None;
            }
            return newui::SyncReturn::Handled;
        });
        target->onTextDroppedAt.add([this](newui::DropTarget&, const std::u16string& text, const newui::Point& at) {
            const classmodel::Type* type = model_->snapshot().findByName(newui::utf16ToUtf8(text));
            if (type != nullptr && model_->addClass(type->id, toDiagram(at))) {
                select(type->id);
            }
            return newui::SyncReturn::Handled;
        });
        setDropTarget(std::move(target));
    }

    void ClassDiagramCanvas::beforeDestruction()
    {
        rowTooltip_.hide();
        if (newui::RunLoop::current()) {
            newui::RunLoop::current().cancelPosts(this);
        }
        newui::SubView::beforeDestruction();
    }

    newui::Point ClassDiagramCanvas::toDiagram(const newui::Point& local) const
    {
        const classmodel::DiagramView& view = model_->document().view;
        return newui::Point(static_cast<float>((local.x + view.scrollX) / view.zoom), static_cast<float>((local.y + view.scrollY) / view.zoom));
    }

    newui::Rect ClassDiagramCanvas::toLocal(const newui::Rect& d) const
    {
        const classmodel::DiagramView& view = model_->document().view;
        return newui::Rect(static_cast<float>(d.left() * view.zoom - view.scrollX), static_cast<float>(d.top() * view.zoom - view.scrollY),
                           static_cast<float>(d.width() * view.zoom), static_cast<float>(d.height() * view.zoom));
    }

    void ClassDiagramCanvas::setZoom(float zoom, const newui::Point& anchor)
    {
        if (inline_ != nullptr) {
            inline_->cancel();   // it would sit over the wrong place
        }
        const float z = zoom < kMinZoom ? kMinZoom : zoom > kMaxZoom ? kMaxZoom : zoom;
        const newui::Point d = toDiagram(anchor);
        classmodel::DiagramView view = model_->document().view;
        view.zoom = z;
        view.scrollX = d.x * z - anchor.x;
        view.scrollY = d.y * z - anchor.y;
        model_->setView(view);
        repaint();
    }

    void ClassDiagramCanvas::scrollBy(float dx, float dy)
    {
        if (inline_ != nullptr && (dx != 0.0f || dy != 0.0f)) {
            inline_->cancel();
        }
        classmodel::DiagramView view = model_->document().view;
        view.scrollX += dx;
        view.scrollY += dy;
        model_->setView(view);
        repaint();
    }

    void ClassDiagramCanvas::repaint()
    {
        if (newui::RootView* root = rootView()) {
            root->markDirty();
        }
    }

    void ClassDiagramCanvas::select(const std::string& id, std::size_t band, std::size_t row)
    {
        selectedId_ = id;
        selectedBand_ = band;
        selectedRow_ = row;
        readChips();
        repaint();
    }

    newui::SyncReturn ClassDiagramCanvas::handleModelChanged(newui::Model&)
    {
        // A selection whose box or row went with the change is dropped.
        const Box* box = selectedId_.empty() ? nullptr : model_->box(selectedId_);
        if (box == nullptr) {
            selectedId_.clear();
            selectedBand_ = selectedRow_ = npos;
        } else if (selectedBand_ != npos && (selectedBand_ >= box->bands.size() || selectedRow_ >= box->bands[selectedBand_].rows.size() ||
                                             box->bands[selectedBand_].folded)) {
            selectedBand_ = selectedRow_ = npos;
        }
        readChips();
        repaint();
        return newui::SyncReturn::Handled;
    }

    ClassDiagramCanvas::Hit ClassDiagramCanvas::hitTest(const newui::Point& local) const
    {
        const newui::Point d = toDiagram(local);
        const bool namesOnly = zoom() < kNamesOnlyBelow;
        const std::vector<Box>& boxes = model_->boxes();
        for (std::size_t i = boxes.size(); i-- > 0;) {   // the last drawn is on top
            const Box& box = boxes[i];
            if (!inside(box.bounds, d)) {
                continue;
            }
            Hit hit;
            hit.id = box.id;
            hit.kind = Hit::Kind::Header;
            if (namesOnly) {
                return hit;
            }
            for (std::size_t b = 0; b < box.bands.size(); ++b) {
                const Band& band = box.bands[b];
                if (inside(band.header, d)) {
                    hit.kind = Hit::Kind::Band;
                    hit.band = b;
                    return hit;
                }
                if (band.folded) {
                    continue;
                }
                for (std::size_t r = 0; r < band.rows.size(); ++r) {
                    if (inside(band.rows[r].bounds, d)) {
                        hit.kind = Hit::Kind::Row;
                        hit.band = b;
                        hit.row = r;
                        return hit;
                    }
                }
            }
            return hit;
        }
        return Hit();
    }

    newui::SyncReturn ClassDiagramCanvas::handleMouseDown(newui::View&, const newui::Point& point, std::uint32_t buttons, std::uint32_t)
    {
        cancelTypeClick();
        rowTooltip_.hide();
        if (newui::RootView* root = rootView()) {
            root->setFocusedSubView(this);
        }
        const Hit hit = hitTest(point);
        if ((buttons & newui::mbmRightButton) != 0) {
            lastMenuAt_ = toDiagram(point);
            if (hit.kind != Hit::Kind::None) {
                select(hit.id, hit.kind == Hit::Kind::Row ? hit.band : npos, hit.row);
            }
            newui::RunLoop::current().post(this, [this, hit]() { showContextMenu(hit); });   // after the press
            return newui::SyncReturn::Handled;
        }
        if ((buttons & newui::mbmLeftButton) == 0) {
            return newui::SyncReturn::Ignored;
        }
        if (inside(addButton(), point)) {
            rowTooltip_.hide();
            beginAddClass();
            return newui::SyncReturn::Handled;
        }
        if (clickSpot(point)) {
            return newui::SyncReturn::Handled;
        }
        dragStart_ = point;
        linkOver_.clear();
        std::string edgeOf;
        if (hit.kind == Hit::Kind::None && onEdge(point, edgeOf)) {
            // Just outside a class's outline: draw a relationship from it.
            select(edgeOf);
            drag_ = Drag::Link;
            linkFrom_ = edgeOf;
            linkAt_ = point;
            return newui::SyncReturn::Handled;
        }
        switch (hit.kind) {
            case Hit::Kind::None: {
                select(std::string());
                drag_ = Drag::Pan;
                const classmodel::DiagramView& view = model_->document().view;
                dragOrigin_ = newui::Point(static_cast<float>(view.scrollX), static_cast<float>(view.scrollY));
                break;
            }
            case Hit::Kind::Band: {
                const Box* box = model_->box(hit.id);
                select(hit.id);
                if (box->state == State::Class && onPlus(box->bands[hit.band], toDiagram(point))) {
                    newui::RunLoop::current().post(this, [this, hit]() { showContextMenu(hit); });   // the band's add items
                    break;
                }
                model_->setFolded(hit.id, box->bands[hit.band].access, !box->bands[hit.band].folded);
                break;
            }
            case Hit::Kind::Row: {
                select(hit.id, hit.band, hit.row);
                if (followsCaret_) {
                    openSelection(false);
                }
                const Box* box = model_->box(hit.id);
                const Row* row = rowAt(hit.id, hit.band, hit.row);
                if (box != nullptr && box->state == State::Class && row != nullptr && !row->node.symbolId.empty() && !row->node.muted) {
                    drag_ = Drag::Row;
                    rowDrag_ = RowDrag();
                    rowDrag_.box = hit.id;
                    rowDrag_.member = row->node.symbolId;
                    rowDrag_.isField = row->isField;
                    rowDrag_.access = box->bands[hit.band].access;
                }
                break;
            }
            case Hit::Kind::Header: {
                select(hit.id);
                drag_ = Drag::Box;
                const Box* box = model_->box(hit.id);
                dragOrigin_ = newui::Point(box->bounds.left(), box->bounds.top());
                break;
            }
        }
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn ClassDiagramCanvas::handleMouseMove(newui::View&, const newui::Point& point, std::uint32_t buttons, std::uint32_t)
    {
        if (drag_ == Drag::None) {
            const bool hover = inside(addButton(), point);
            if (hover != addHover_) {
                addHover_ = hover;
                repaint();
            }
            if (hover && rootView() != nullptr) {
                const newui::Point screen = localToScreen(newui::Point(point.x, point.y + kTooltipOffset));
                rowTooltip_.show(newui::win32::toHWND(rootView()->windowHandle()), long(screen.x), long(screen.y), L"Add Class (N)");
                return newui::SyncReturn::Handled;
            }
            showRowProblems(point);
            return newui::SyncReturn::Ignored;
        }
        rowTooltip_.hide();
        if ((buttons & newui::mbmLeftButton) == 0) {
            drag_ = Drag::None;
            return newui::SyncReturn::Ignored;
        }
        const float dx = point.x - dragStart_.x;
        const float dy = point.y - dragStart_.y;
        if (drag_ == Drag::Row) {
            if (!rowDrag_.started && dx * dx + dy * dy >= kRowDragStart) {
                rowDrag_.started = true;
                model_->showEmptyBands(rowDrag_.box);
            }
            if (rowDrag_.started) {
                updateDrop(point);
            }
            return newui::SyncReturn::Handled;
        }
        if (drag_ == Drag::Link) {
            linkAt_ = point;
            linkOver_ = boxUnder(point, linkFrom_);
            repaint();
            return newui::SyncReturn::Handled;
        }
        if (drag_ == Drag::Pan) {
            classmodel::DiagramView view = model_->document().view;
            view.scrollX = dragOrigin_.x - dx;
            view.scrollY = dragOrigin_.y - dy;
            model_->setView(view);
            repaint();
        } else if (dx * dx + dy * dy >= 9.0f) {
            model_->moveBox(selectedId_, std::round(dragOrigin_.x + dx / zoom()), std::round(dragOrigin_.y + dy / zoom()));
            // A header dropped on another class draws a relationship (§5.4): that class is the target.
            const std::string over = boxUnder(point, selectedId_);
            if (over != linkOver_) {
                linkOver_ = over;
                repaint();
            }
        }
        return newui::SyncReturn::Handled;
    }

    void ClassDiagramCanvas::showRowProblems(const newui::Point& point)
    {
        const Hit hit = hitTest(point);
        const Box* box = hit.kind == Hit::Kind::Row ? model_->box(hit.id) : nullptr;
        const std::string* problems = box != nullptr && hit.band < box->bands.size() && hit.row < box->bands[hit.band].rows.size()
                                          ? &box->bands[hit.band].rows[hit.row].node.problems
                                          : nullptr;
        if (problems == nullptr || problems->empty() || rootView() == nullptr) {
            rowTooltip_.hide();
            return;
        }
        const newui::Point screen = localToScreen(newui::Point(point.x, point.y + kTooltipOffset));
        rowTooltip_.show(newui::win32::toHWND(rootView()->windowHandle()), long(screen.x), long(screen.y), newui::utf8ToWide(*problems));
    }

    newui::SyncReturn ClassDiagramCanvas::handleMouseUp(newui::View&, const newui::Point& point, std::uint32_t, std::uint32_t keys)
    {
        if (drag_ == Drag::Row) {
            drag_ = Drag::None;
            const bool moved = rowDrag_.started;
            if (moved) {
                updateDrop(point);
                finishRowDrag((keys & newui::kmShift) != 0 || ::GetKeyState(VK_SHIFT) < 0);
            }
            endRowDrag();
            if (!moved && pendingTypeSet_) {
                // A slow second click (as Explorer's rename): a key, another click or a double-click first cancels it.
                pendingTypeSet_ = false;
                const Spot s = pendingType_;
                cancelTypeClick();
                typeTimer_ = newui::RunLoop::current().postDelayed(this, std::chrono::milliseconds(::GetDoubleClickTime()), [this, s]() {
                    typeTimer_ = newui::RunLoop::kInvalidTimerHandle;
                    activateSpot(s);
                    return true;
                });
            }
            return newui::SyncReturn::Handled;
        }
        pendingTypeSet_ = false;
        if (drag_ == Drag::Link) {
            drag_ = Drag::None;
            const std::string from = linkFrom_;
            const std::string over = boxUnder(point, from);
            linkFrom_.clear();
            linkOver_.clear();
            dropPoint_ = toDiagram(point);
            repaint();
            if (!over.empty()) {
                newui::RunLoop::current().post(this, [this, from, over]() { showRelationChooser(from, over); });
            } else if (hitTest(point).kind == Hit::Kind::None && editable(from)) {
                // To empty space: Add Class in place first; the chooser follows once the class shows.
                pendingLinkFrom_ = from;
                pendingLinkTo_.clear();
                beginAddClass(newui::Point(dropPoint_.x - kDraftWidth * 0.5f, dropPoint_.y - kDraftHeight * 0.5f));
            }
            return newui::SyncReturn::Handled;
        }
        if (drag_ == Drag::Box && !linkOver_.empty()) {
            // Back where it was: the drop meant a relationship.
            const std::string from = selectedId_;
            const std::string over = linkOver_;
            linkOver_.clear();
            drag_ = Drag::None;
            model_->moveBox(from, dragOrigin_.x, dragOrigin_.y);
            dropPoint_ = toDiagram(point);
            newui::RunLoop::current().post(this, [this, from, over]() { showRelationChooser(from, over); });
            return newui::SyncReturn::Handled;
        }
        const bool dragging = drag_ != Drag::None;
        drag_ = Drag::None;
        return dragging ? newui::SyncReturn::Handled : newui::SyncReturn::Ignored;
    }

    newui::SyncReturn ClassDiagramCanvas::handleDoubleClick(newui::View&, const newui::Point& point, std::uint32_t, std::uint32_t)
    {
        cancelTypeClick();
        const Hit hit = hitTest(point);
        if (hit.kind == Hit::Kind::None && !draft_.active) {
            drag_ = Drag::None;
            const newui::Point d = toDiagram(point);
            beginAddClass(newui::Point(d.x - kDraftWidth * 0.5f, d.y - kDraftHeight * 0.5f));
            return newui::SyncReturn::Handled;
        }
        if (hit.kind == Hit::Kind::None || hit.kind == Hit::Kind::Band) {
            return newui::SyncReturn::Ignored;
        }
        drag_ = Drag::None;
        select(hit.id, hit.kind == Hit::Kind::Row ? hit.band : npos, hit.row);
        const Box* box = model_->box(hit.id);
        if (box->state == State::Missing) {
            onFindByName(*this, hit.id);
        } else {
            openSelection(true);
        }
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn ClassDiagramCanvas::handleWheel(newui::View&, const newui::Point& point, float delta)
    {
        if (::GetKeyState(VK_CONTROL) < 0) {
            setZoom(zoom() * std::pow(1.1f, delta / 120.0f), point);
        } else if (::GetKeyState(VK_SHIFT) < 0) {
            scrollBy(-delta * kWheelStep, 0.0f);
        } else {
            scrollBy(0.0f, -delta * kWheelStep);
        }
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn ClassDiagramCanvas::handleKeyDown(newui::View&, std::uint32_t keys, int, int, std::uint32_t vk)
    {
        cancelTypeClick();
        if (vk == newui::vkLetterZ && (keys & newui::kmCtrl) != 0 && (keys & newui::kmShift) == 0) {
            onUndoWanted(*this);
            return newui::SyncReturn::Handled;
        }
        if (vk == newui::vkEscape && drag_ == Drag::Row) {
            drag_ = Drag::None;
            endRowDrag();
            return newui::SyncReturn::Handled;
        }
        if (vk == newui::vkEscape && drag_ == Drag::Link) {
            drag_ = Drag::None;
            linkFrom_.clear();
            linkOver_.clear();
            repaint();
            return newui::SyncReturn::Handled;
        }
        // Alt+Up/Down: access; Alt+Shift+Up/Down: order in the band; Delete: the member.
        if ((keys & newui::kmAlt) != 0 && (vk == newui::vkUpArrow || vk == newui::vkDownArrow)) {
            const int step = vk == newui::vkUpArrow ? -1 : 1;
            stepSelected((keys & newui::kmShift) != 0, step);
            return newui::SyncReturn::Handled;
        }
        if (vk == newui::vkDelete && selectedBand_ != npos) {
            deleteSelectedRow();
            return newui::SyncReturn::Handled;
        }
        if (vk == newui::vkF2 && keys == 0) {
            renameSelected();
            return newui::SyncReturn::Handled;
        }
        if (vk == newui::vkLetterN && keys == 0) {
            beginAddClass();
            return newui::SyncReturn::Handled;
        }
        if (model_->boxes().empty()) {
            return newui::SyncReturn::Ignored;
        }
        if (selectedId_.empty() && (vk == newui::vkLeftArrow || vk == newui::vkRightArrow || vk == newui::vkUpArrow || vk == newui::vkDownArrow)) {
            const std::string& focus = model_->document().focus;
            select(model_->box(focus) != nullptr ? focus : model_->boxes().front().id);
            reveal(model_->box(selectedId_)->bounds);
            return newui::SyncReturn::Handled;
        }
        switch (vk) {
            case newui::vkLeftArrow: moveBetweenBoxes(-1, 0); return newui::SyncReturn::Handled;
            case newui::vkRightArrow: moveBetweenBoxes(1, 0); return newui::SyncReturn::Handled;
            case newui::vkUpArrow: moveWithinBox(-1); return newui::SyncReturn::Handled;
            case newui::vkDownArrow: moveWithinBox(1); return newui::SyncReturn::Handled;
            case newui::vkReturn: openSelection(true); return newui::SyncReturn::Handled;
            default: return newui::SyncReturn::Ignored;
        }
    }

    void ClassDiagramCanvas::moveBetweenBoxes(int dx, int dy)
    {
        const Box* from = model_->box(selectedId_);
        if (from == nullptr) {
            return;
        }
        const newui::Point c = centerOf(from->bounds);
        const Box* best = nullptr;
        float bestScore = 0.0f;
        for (const Box& box : model_->boxes()) {
            if (box.id == from->id) {
                continue;
            }
            const newui::Point o = centerOf(box.bounds);
            const float along = dx != 0 ? (o.x - c.x) * static_cast<float>(dx) : (o.y - c.y) * static_cast<float>(dy);
            const float across = dx != 0 ? std::fabs(o.y - c.y) : std::fabs(o.x - c.x);
            if (along <= 1.0f) {
                continue;
            }
            const float score = along + across * 2.0f;
            if (best == nullptr || score < bestScore) {
                best = &box;
                bestScore = score;
            }
        }
        if (best != nullptr) {
            select(best->id);
            reveal(best->bounds);
            if (followsCaret_) {
                openSelection(false);
            }
        }
    }

    void ClassDiagramCanvas::moveWithinBox(int step)
    {
        const Box* box = model_->box(selectedId_);
        if (box == nullptr) {
            return;
        }
        const std::vector<std::pair<std::size_t, std::size_t>> lines = linesOf(*box);
        std::size_t at = 0;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].first == selectedBand_ && lines[i].second == selectedRow_) {
                at = i;
            }
        }
        // Past the header or the last row: the next box that way.
        if ((step < 0 && at == 0) || (step > 0 && at + 1 >= lines.size())) {
            moveBetweenBoxes(0, step);
            return;
        }
        const std::size_t next = step < 0 ? at - 1 : at + 1;
        select(box->id, lines[next].first, lines[next].second);
        const newui::Rect line = lines[next].first == npos ? box->header : box->bands[lines[next].first].rows[lines[next].second].bounds;
        reveal(line);
        if (followsCaret_) {
            openSelection(false);
        }
    }

    void ClassDiagramCanvas::reveal(const newui::Rect& diagram)
    {
        const newui::Rect r = toLocal(diagram);
        const newui::Rect bounds = getClientBounds();
        float dx = 0.0f;
        float dy = 0.0f;
        if (r.right() > bounds.width()) {
            dx = r.right() - bounds.width() + 20.0f;
        }
        if (r.left() - dx < 0.0f) {
            dx = r.left() - 20.0f;
        }
        if (r.bottom() > bounds.height()) {
            dy = r.bottom() - bounds.height() + 20.0f;
        }
        if (r.top() - dy < 0.0f) {
            dy = r.top() - 20.0f;
        }
        if (dx != 0.0f || dy != 0.0f) {
            scrollBy(dx, dy);
        }
    }

    void ClassDiagramCanvas::openSelection(bool activate)
    {
        const Box* box = model_->box(selectedId_);
        if (box == nullptr) {
            return;
        }
        if (selectedBand_ != npos && selectedBand_ < box->bands.size() && selectedRow_ < box->bands[selectedBand_].rows.size()) {
            const ExplorerNode& node = box->bands[selectedBand_].rows[selectedRow_].node;
            if (!node.path.empty()) {
                onOpenLocation(*this, node.path, node.line, activate);
            }
            return;
        }
        if (!box->path.empty()) {
            onOpenLocation(*this, box->path, box->line, activate);
        }
    }

    void ClassDiagramCanvas::showContextMenu(const Hit& hit)
    {
        const newui::RootView* root = rootView();
        if (root == nullptr) {
            return;
        }
        auto* menu = createOwned<newui::MenuItem>();
        auto add = [this, menu](const std::string& label, std::function<void()> command) {
            newui::MenuItem* entry = menu->addChild(new newui::MenuItem(label));
            entry->onClick.add([this, command](newui::MenuItem&) {
                newui::RunLoop::current().post(this, command);   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        };
        const Box* box = hit.kind == Hit::Kind::None ? nullptr : model_->box(hit.id);
        const std::string id = hit.id;
        if (box != nullptr && box->state == State::Class) {
            addMemberItems(*menu, hit);
            if (!menu->children().empty()) {
                menu->addChild(new newui::MenuItem("-"))->setSeparator(true);
            }
            add("Go to &Declaration", [this]() { openSelection(true); });
            add("Add &Related", [this, id]() { model_->addRelated(id); });
        }
        if (box != nullptr && box->state == State::Missing) {
            add("&Find by Name...", [this, id]() { onFindByName(*this, id); });
        }
        if (box != nullptr) {
            add("Re&move from Diagram", [this, id]() { model_->remove(id); });
        }
        if (box == nullptr) {
            const newui::Point at = lastMenuAt_;
            add("Add &Class\tN", [this, at]() { beginAddClass(newui::Point(at.x - kDraftWidth * 0.5f, at.y - kDraftHeight * 0.5f)); });
            add("Re-&layout", [this]() { model_->relayout(); });
        }
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu contextMenu;
        contextMenu.show(root->windowHandle(), *menu, at.x, at.y);
        menu->free();
    }

    // --- member edits (CL-3b) -------------------------------------------------------------------------------------------

    const ClassDiagramModel::Row* ClassDiagramCanvas::rowAt(const std::string& id, std::size_t band, std::size_t row) const
    {
        const Box* box = model_->box(id);
        if (box == nullptr || band >= box->bands.size() || row >= box->bands[band].rows.size()) {
            return nullptr;
        }
        return &box->bands[band].rows[row];
    }

    const ClassEditBackend* ClassDiagramCanvas::backendFor(const std::string& id) const
    {
        const classmodel::Type* type = model_->snapshot().find(id);
        const ClassEditBackend* backend = nullptr;
        if (type != nullptr) {
            const_cast<ClassDiagramCanvas*>(this)->onBackendWanted.syncCallFirst(*const_cast<ClassDiagramCanvas*>(this),
                                                                                  type->language, backend);
        }
        return backend;
    }

    void ClassDiagramCanvas::requestEdit(MemberEditRequest request)
    {
        // Not from inside the gesture: the edit may open tabs.
        newui::RunLoop::current().post(this, [this, request]() { onMemberEdit(*this, request); });
    }

    void ClassDiagramCanvas::addMemberItems(newui::MenuItem& menu, const Hit& hit)
    {
        MemberMenuPlace place;
        place.classId = hit.id;
        if (hit.kind == Hit::Kind::Row) {
            const Row* row = rowAt(hit.id, hit.band, hit.row);
            if (row == nullptr || row->node.symbolId.empty() || row->node.muted) {
                return;
            }
            place.memberId = row->node.symbolId;
        } else if (hit.kind == Hit::Kind::Band) {
            place.isBand = true;
            place.band = model_->box(hit.id)->bands[hit.band].access;
        }
        addMemberEditItems(menu, model_->snapshot(), backendFor(hit.id), place, [this](const MemberEditAction& action) {
            newui::RunLoop::current().post(this, [this, action]() { runAction(action); });   // after the menu has closed
        });
    }

    void ClassDiagramCanvas::runAction(MemberEditAction action)
    {
        std::string current;
        MemberText what = MemberText::Comment;
        if (needsMemberText(action, what)) {
            onMemberTextWanted.syncCallFirst(*this, action.request.classId, action.request.memberId, what, current);
        }
        if ((action.ask == MemberEditAction::Ask::Rename || action.ask == MemberEditAction::Ask::FieldType) && beginInline(action, current)) {
            return;
        }
        if (askMemberEditText(static_cast<newui::View*>(this), model_->snapshot(), action, current)) {
            onMemberEdit(*this, action.request);
        }
    }

    bool ClassDiagramCanvas::beginInline(const MemberEditAction& action, const std::string& current)
    {
        const Box* box = model_->box(action.request.classId);
        if (box == nullptr) {
            return false;
        }
        newui::Rect over = box->header;
        if (!action.request.memberId.empty()) {
            const Row* found = nullptr;
            for (const ClassDiagramModel::Band& band : box->bands) {
                for (const Row& row : band.rows) {
                    found = !band.folded && row.node.symbolId == action.request.memberId ? &row : found;
                }
            }
            if (found == nullptr) {
                return false;
            }
            over = found->bounds;
        }
        ensureInline();
        inlineKind_ = Inline::Member;
        inlineRequest_ = action.request;
        const bool type = action.ask == MemberEditAction::Ask::FieldType;
        reveal(over);
        inline_->begin(toLocal(over), type ? current : currentName(model_->snapshot(), action.request), type);
        return true;
    }

    void ClassDiagramCanvas::renameSelected()
    {
        if (selectedId_.empty()) {
            return;
        }
        MemberEditAction action;
        action.request.op = MemberEditRequest::Op::Rename;
        action.request.classId = selectedId_;
        action.ask = MemberEditAction::Ask::Rename;
        if (selectedBand_ != npos) {
            const Row* row = rowAt(selectedId_, selectedBand_, selectedRow_);
            if (row == nullptr || row->node.symbolId.empty() || row->node.muted) {
                return;
            }
            action.request.memberId = row->node.symbolId;
        }
        const ClassEditBackend* backend = backendFor(selectedId_);
        const classmodel::Type* type = model_->snapshot().find(selectedId_);
        if (backend == nullptr || type == nullptr || !backend->supports(MemberEditRequest::Op::Rename)) {
            return;
        }
        if (!action.request.memberId.empty()) {
            classmodel::Access access = classmodel::Access::None;
            bool isField = false;
            if (!memberAccess(*type, action.request.memberId, access, isField) || !backend->notEditable(*type, action.request.memberId).empty()) {
                return;
            }
        }
        runAction(action);
    }

    void ClassDiagramCanvas::stepSelected(bool order, int step)
    {
        const Row* row = rowAt(selectedId_, selectedBand_, selectedRow_);
        const classmodel::Type* type = model_->snapshot().find(selectedId_);
        if (row == nullptr || type == nullptr || row->node.symbolId.empty() || row->node.muted) {
            return;
        }
        MemberEditRequest r;
        if (order ? orderStep(*type, row->node.symbolId, step, r) : accessStep(*type, row->node.symbolId, step, r)) {
            requestEdit(r);
        }
    }

    void ClassDiagramCanvas::deleteSelectedRow()
    {
        const Row* row = rowAt(selectedId_, selectedBand_, selectedRow_);
        if (row == nullptr || row->node.symbolId.empty() || row->node.muted) {
            return;
        }
        MemberEditRequest r;
        r.op = MemberEditRequest::Op::Delete;
        r.classId = selectedId_;
        r.memberId = row->node.symbolId;
        requestEdit(r);
    }

    bool ClassDiagramCanvas::onPlus(const Band& band, const newui::Point& diagram) const
    {
        return diagram.x >= band.header.right() - kPlusWidth;
    }

    void ClassDiagramCanvas::updateDrop(const newui::Point& local)
    {
        dropAt_ = DropAt();
        dropBox_ = boxUnder(local, rowDrag_.box);
        const Hit hit = hitTest(local);
        if (hit.id == rowDrag_.box && (hit.kind == Hit::Kind::Band || hit.kind == Hit::Kind::Row)) {
            dropAt_.band = hit.band;
            if (hit.kind == Hit::Kind::Row) {
                dropAt_.row = hit.row;
                const newui::Rect r = toLocal(model_->box(hit.id)->bands[hit.band].rows[hit.row].bounds);
                dropAt_.after = local.y > r.top() + r.height() * 0.5f;
            }
        }
        repaint();
    }

    void ClassDiagramCanvas::finishRowDrag(bool shift)
    {
        if (!dropBox_.empty()) {
            // On another class: what it means is asked at the drop.
            const std::string from = rowDrag_.box;
            const std::string member = rowDrag_.member;
            const std::string to = dropBox_;
            newui::RunLoop::current().post(this, [this, from, member, to]() { showTransferChooser(from, member, to); });
            return;
        }
        const Box* box = model_->box(rowDrag_.box);
        if (box == nullptr || dropAt_.band >= box->bands.size()) {
            return;
        }
        const Band& band = box->bands[dropAt_.band];
        MemberEditRequest r;
        r.classId = rowDrag_.box;
        r.memberId = rowDrag_.member;
        if (band.access != rowDrag_.access) {
            r.op = MemberEditRequest::Op::Access;
            r.access = band.access;
            r.moveField = shift && rowDrag_.isField;
            requestEdit(r);
            return;
        }
        if (dropAt_.row >= band.rows.size()) {
            return;
        }
        const Row& target = band.rows[dropAt_.row];
        if (target.node.symbolId == rowDrag_.member || target.isField != rowDrag_.isField || target.node.muted) {
            return;
        }
        r.op = MemberEditRequest::Op::Move;
        r.anchorId = target.node.symbolId;
        r.after = dropAt_.after;
        requestEdit(r);
    }

    void ClassDiagramCanvas::endRowDrag()
    {
        rowDrag_ = RowDrag();
        dropAt_ = DropAt();
        dropBox_.clear();
        model_->showEmptyBands(std::string());
        repaint();
    }

    void ClassDiagramCanvas::paintDrop(BLContext& ctx) const
    {
        if (drag_ != Drag::Row || !rowDrag_.started) {
            return;
        }
        if (!dropBox_.empty()) {
            // Another class: the whole box is the target.
            if (const Box* target = model_->box(dropBox_)) {
                ctx.set_stroke_style(role(UIColorRole::HighlightBackground));
                ctx.set_stroke_width(2.5);
                ctx.stroke_rect(BLRect(target->bounds.left() - 2.0, target->bounds.top() - 2.0, target->bounds.width() + 4.0,
                                       target->bounds.height() + 4.0));
            }
            return;
        }
        const Box* box = model_->box(rowDrag_.box);
        if (box == nullptr || dropAt_.band >= box->bands.size()) {
            return;
        }
        const Band& band = box->bands[dropAt_.band];
        const BLRgba32 accent = role(UIColorRole::HighlightBackground);   // the selection colour marks the target
        ctx.set_stroke_style(accent);
        if (band.access != rowDrag_.access || dropAt_.row >= band.rows.size()) {
            // Another band: the band is the target.
            float bottom = band.header.bottom();
            if (!band.folded && !band.rows.empty()) {
                bottom = band.rows.back().bounds.bottom();
            }
            ctx.set_stroke_width(2.0);
            ctx.stroke_rect(BLRect(band.header.left() + 1.0, band.header.top() + 1.0, band.header.width() - 2.0, bottom - band.header.top() - 2.0));
            return;
        }
        const newui::Rect& r = band.rows[dropAt_.row].bounds;
        const double y = dropAt_.after ? r.bottom() : r.top();
        ctx.set_stroke_width(2.0);
        ctx.stroke_line(r.left() + 4.0, y, r.right() - 4.0, y);
    }

    // --- painting -----------------------------------------------------------------------------------------------------

    void ClassDiagramCanvas::paint(BLContext& ctx)
    {
        const newui::Rect bounds = getClientBounds();
        ctx.set_fill_style(role(UIColorRole::ContentBackground));
        ctx.fill_rect(BLRect(0, 0, bounds.width(), bounds.height()));

        uiFont_ = newui::FontManager::getSystemFont(newui::SystemUIFont::Message);
        uiFont_.setSize(kFontSize);
        boldFont_ = uiFont_;
        boldFont_.setBold(true);
        smallFont_ = uiFont_;
        smallFont_.setSize(kSmallFontSize);
        monoFont_ = newui::FontManager::monospaceFont(kSmallFontSize);
        bigFont_ = boldFont_;
        bigFont_.setSize(kFontSize * 1.6f);

        const classmodel::DiagramView& view = model_->document().view;
        const bool namesOnly = view.zoom < kNamesOnlyBelow;
        ctx.save();
        ctx.clip_to_rect(BLRect(0, 0, bounds.width(), bounds.height()));
        ctx.translate(-view.scrollX, -view.scrollY);
        ctx.scale(view.zoom);
        spots_.clear();
        paintEdges(ctx);
        for (const Box& box : model_->boxes()) {
            paintBox(ctx, box, namesOnly);
        }
        if (!namesOnly) {
            paintChips(ctx);
        }
        paintDraft(ctx);
        paintDrop(ctx);
        paintLink(ctx);
        ctx.restore();
        paintAddButton(ctx);

        // A relationship drawn to empty space: the new class gets the chooser once the index has it.
        if (!pendingLinkTo_.empty() && model_->snapshot().find(pendingLinkTo_) != nullptr && model_->box(pendingLinkTo_) != nullptr &&
            !model_->box(pendingLinkTo_)->pending) {
            const std::string from = pendingLinkFrom_;
            const std::string to = pendingLinkTo_;
            pendingLinkFrom_.clear();
            pendingLinkTo_.clear();
            dropPoint_ = newui::Point(model_->box(to)->bounds.left(), model_->box(to)->bounds.bottom() + 4.0f);
            newui::RunLoop::current().post(this, [this, from, to]() { showRelationChooser(from, to); });
        }

        // A template parameter just added: its name is selected for typing once its box shows it.
        if (!pendingParameter_.empty()) {
            for (const Spot& s : spots_) {
                const Box* owner = model_->box(s.box);
                if (s.kind == Spot::Kind::TemplateParameter && s.text == pendingParameter_ && owner != nullptr && owner->name == pendingBox_) {
                    pendingParameter_.clear();
                    const Spot found = s;
                    newui::RunLoop::current().post(this, [this, found]() {
                        inlineBox_ = found.box;
                        inlineText_ = found.text;
                        beginInlineAt(Inline::TemplateParameter, found.rect, found.text, false);
                    });
                    break;
                }
            }
        }

        if (model_->boxes().empty()) {
            BLFont* font = uiFont_.blFont();
            const std::string hint = "Drag classes here from the Symbols view, or use Show in New Diagram on a class.";
            text(ctx, font, 16.0, 28.0, hint, role(UIColorRole::DisabledText));
        }
    }

    newui::Point ClassDiagramCanvas::edgeEnd(const Box& box, const newui::Point& toward) const
    {
        // Where the line from the box's centre to `toward` leaves the box.
        const newui::Point c = centerOf(box.bounds);
        const double dx = toward.x - c.x;
        const double dy = toward.y - c.y;
        if (std::fabs(dx) < 0.001 && std::fabs(dy) < 0.001) {
            return c;
        }
        const double hw = box.bounds.width() * 0.5;
        const double hh = box.bounds.height() * 0.5;
        const double tx = std::fabs(dx) > 0.001 ? hw / std::fabs(dx) : 1e9;
        const double ty = std::fabs(dy) > 0.001 ? hh / std::fabs(dy) : 1e9;
        const double t = tx < ty ? tx : ty;
        return newui::Point(static_cast<float>(c.x + dx * t), static_cast<float>(c.y + dy * t));
    }

    newui::Rect ClassDiagramCanvas::edgeLabel(std::size_t index) const
    {
        const Edge& edge = model_->edges()[index];
        const Box* from = model_->box(edge.from);
        const Box* to = model_->box(edge.to);
        if (from == nullptr || to == nullptr || edge.style == EdgeStyle::Inherits) {
            return newui::Rect();
        }
        // Edges between the same two boxes stack their labels.
        std::size_t nth = 0;
        for (std::size_t i = 0; i < index; ++i) {
            const Edge& other = model_->edges()[i];
            if ((other.from == edge.from && other.to == edge.to) || (other.from == edge.to && other.to == edge.from)) {
                ++nth;
            }
        }
        const newui::Point a = edgeEnd(*from, centerOf(to->bounds));
        const newui::Point b = edgeEnd(*to, centerOf(from->bounds));
        const float w = static_cast<float>(edge.badge.size() + edge.member.size()) * ClassDiagramModel::kBadgeCharWidth + 36.0f;
        const float h = 16.0f;
        return newui::Rect((a.x + b.x) * 0.5f - w * 0.5f, (a.y + b.y) * 0.5f - h * 0.5f + static_cast<float>(nth) * (h + 3.0f), w, h);
    }

    void ClassDiagramCanvas::paintEdges(BLContext& ctx) const
    {
        BLFont* font = smallFont_.blFont();
        const BLRgba32 background = role(UIColorRole::ContentBackground);
        const std::vector<Edge>& edges = model_->edges();
        for (std::size_t i = 0; i < edges.size(); ++i) {
            const Edge& edge = edges[i];
            const Box* from = model_->box(edge.from);
            const Box* to = model_->box(edge.to);
            if (from == nullptr || to == nullptr) {
                continue;
            }
            const newui::Point a = edgeEnd(*from, centerOf(to->bounds));
            const newui::Point b = edgeEnd(*to, centerOf(from->bounds));
            const BLRgba32 color = edgeColor(edge.style);
            ctx.set_stroke_style(color);
            ctx.set_stroke_width(edge.style == EdgeStyle::Owns ? 1.6 : 1.2);
            strokeLine(ctx, a, b, edge.style == EdgeStyle::Weak || edge.style == EdgeStyle::Unknown);
            if (edge.style == EdgeStyle::Inherits) {
                drawHead(ctx, b, a, Head::Triangle, color, background);   // hollow, at the base
                continue;
            }
            if (edge.style == EdgeStyle::Owns) {
                drawHead(ctx, a, b, Head::Diamond, color, color);        // filled, at the owner
            }
            drawHead(ctx, b, a, Head::Arrow, color, color);

            // The worded badge, then the field's icon and name; the label opens the field's ownership menu.
            const newui::Rect label = edgeLabel(i);
            if (const classmodel::Type* holder = model_->snapshot().find(edge.from)) {
                for (const classmodel::Field& field : holder->fields) {
                    if (field.name == edge.member && from->state == State::Class) {
                        addSpot(Spot::Kind::Badge, label, edge.from, field.id, edge.badge);
                    }
                }
            }
            ctx.set_fill_style(background);
            ctx.fill_round_rect(BLRoundRect(label.left(), label.top(), label.width(), label.height(), 4.0, 4.0));
            ctx.set_stroke_style(color);
            ctx.set_stroke_width(0.8);
            ctx.stroke_round_rect(BLRoundRect(label.left(), label.top(), label.width(), label.height(), 4.0, 4.0));
            const double baseline = baselineIn(font, label.top(), label.height());
            double x = label.left() + 5.0;
            text(ctx, font, x, baseline, edge.badge, color);
            x += width(font, edge.badge) + 6.0;
            ExplorerNode field;
            field.kind = ExplorerNode::Kind::Field;
            const ExplorerIcon icon = explorerIconFor(field);
            if (!icon.empty()) {
                const std::string resource = explorerIconPath(icon, UIColorManager::isDarkMode());
                if (icon.themed) {
                    x += newui::Item::paintItemIcon(ctx, x, label.top() + label.height() * 0.5, resource, 12.0f, 3.0f);
                } else if (const BLImage* image = tintedIcon(resource, 12, role(UIColorRole::ControlText))) {
                    ctx.blit_image(BLPoint(x, label.top() + 2.0), *image);
                    x += 15.0;
                }
            }
            text(ctx, font, x, baseline, edge.member, role(UIColorRole::ControlText));
        }
    }

    void ClassDiagramCanvas::paintBox(BLContext& ctx, const Box& box, bool namesOnly) const
    {
        const bool selected = box.id == selectedId_;
        const bool boxSelected = selected && selectedBand_ == npos;
        const newui::Rect& r = box.bounds;
        const BLRgba32 text1 = role(UIColorRole::ControlText);
        const BLRgba32 muted = role(UIColorRole::DisabledText);
        const BLRgba32 border = role(UIColorRole::ControlBorder);
        const BLRgba32 accent = role(UIColorRole::LinkText);
        const BLRoundRect shape(r.left(), r.top(), r.width(), r.height(), 6.0, 6.0);

        ctx.set_fill_style(box.state == State::Class ? role(UIColorRole::ControlBackground) : role(UIColorRole::ContentBackground));
        ctx.fill_round_rect(shape);
        if (box.state == State::Class) {
            ctx.set_stroke_style(selected ? accent : border);
            ctx.set_stroke_width(selected ? 2.0 : 1.0);
            ctx.stroke_round_rect(shape);
        } else {
            // Outside the project or not found: a dashed outline.
            ctx.set_stroke_style(selected ? accent : muted);
            ctx.set_stroke_width(selected ? 1.6 : 1.0);
            const newui::Point corners[4] = { newui::Point(r.left(), r.top()), newui::Point(r.right(), r.top()),
                                              newui::Point(r.right(), r.bottom()), newui::Point(r.left(), r.bottom()) };
            for (int i = 0; i < 4; ++i) {
                strokeLine(ctx, corners[i], corners[(i + 1) % 4], true);
            }
        }

        ExplorerNode iconNode;
        iconNode.kind = box.kind;
        const ExplorerIcon icon = explorerIconFor(iconNode);
        auto paintIcon = [&](double x, double centerY, float size, BLRgba32 tint) {
            if (icon.empty()) {
                return;
            }
            const std::string resource = explorerIconPath(icon, UIColorManager::isDarkMode());
            if (icon.themed) {
                newui::Item::paintItemIcon(ctx, x, centerY, resource, size, 0.0f);
            } else if (const BLImage* image = tintedIcon(resource, static_cast<int>(size), tint)) {
                ctx.blit_image(BLPoint(x, centerY - size * 0.5), *image);
            }
        };

        if (namesOnly || box.state != State::Class) {
            BLFont* font = namesOnly ? bigFont_.blFont() : boldFont_.blFont();
            const bool two = box.state != State::Class;
            const double top = r.top() + (two ? 4.0 : 0.0);
            const double lineHeight = two ? ClassDiagramModel::kHeaderHeight - 6.0 : r.height();
            const double room = r.width() - 16.0 - (namesOnly ? 0.0 : 22.0);
            const std::string name = fit(font, box.name, room);
            const double nameWidth = width(font, name);
            double x = namesOnly ? r.left() + (r.width() - nameWidth) * 0.5 : r.left() + 30.0;
            if (!namesOnly) {
                paintIcon(r.left() + 8.0, top + lineHeight * 0.5, 16.0f, muted);
            }
            text(ctx, font, x, baselineIn(font, top, lineHeight), name, box.state == State::Class ? text1 : muted);
            if (two && !namesOnly) {
                BLFont* smallFont = smallFont_.blFont();
                const std::string note = box.state == State::Outside ? "outside the project"
                                       : box.pending ? "being added..."
                                       : model_->ready() ? "not found" : "reading the project...";
                text(ctx, smallFont, r.left() + 30.0, baselineIn(smallFont, top + lineHeight, 14.0), note,
                     box.state == State::Missing && model_->ready() && !box.pending ? warnColor() : muted);
            }
            return;
        }

        // Header: stereotype, icon and name.
        BLFont* bold = boldFont_.blFont();
        BLFont* smallFont = smallFont_.blFont();
        BLFont* ui = uiFont_.blFont();
        BLFont* mono = monoFont_.blFont();
        const newui::Rect& h = box.header;
        if (boxSelected) {
            ctx.set_fill_style(role(UIColorRole::HighlightBackground));
            ctx.fill_round_rect(BLRoundRect(h.left() + 1.0, h.top() + 1.0, h.width() - 2.0, h.height() - 2.0, 5.0, 5.0));
        }
        const BLRgba32 headerText = boxSelected ? role(UIColorRole::HighlightText) : text1;
        double nameTop = h.top();
        if (!box.stereotype.empty()) {
            const std::string label = "\xC2\xAB" + box.stereotype + "\xC2\xBB";   // guillemets
            text(ctx, smallFont, h.left() + (h.width() - width(smallFont, label)) * 0.5, baselineIn(smallFont, h.top() + 3.0, ClassDiagramModel::kStereotypeHeight),
                 label, boxSelected ? headerText : muted);
            nameTop += ClassDiagramModel::kStereotypeHeight;
        }
        const double nameHeight = ClassDiagramModel::kHeaderHeight;
        const std::string name = fit(bold, box.name, h.width() - 40.0 - width(bold, box.templateArguments));
        const double argsWidth = name == box.name ? width(bold, box.templateArguments) : 0.0;
        const double nameX = h.left() + (h.width() - width(bold, name) - argsWidth) * 0.5;
        paintIcon(nameX - 22.0 > h.left() + 4.0 ? nameX - 22.0 : h.left() + 4.0, nameTop + nameHeight * 0.5, 16.0f, headerText);
        text(ctx, bold, nameX, baselineIn(bold, nameTop, nameHeight), name, headerText);
        if (argsWidth > 0.0) {
            text(ctx, bold, nameX + width(bold, name), baselineIn(bold, nameTop, nameHeight), box.templateArguments,
                 boxSelected ? headerText : toneColor(ExplorerNode::Tone::Template));
        }
        const bool canEdit = editable(box.id);
        const classmodel::Type* type = canEdit ? model_->snapshot().find(box.id) : nullptr;
        const bool templates = supports(box.id, MemberEditRequest::Op::TemplateParameter);
        const bool types = supports(box.id, MemberEditRequest::Op::FieldType);
        if (type != nullptr && templates) {
            // Each parameter: click to rename it (positions measured along "<T, N>").
            if (argsWidth > 0.0) {
                double px = nameX + width(bold, name) + width(bold, "<");
                for (std::size_t i = 0; i < type->templateParams.size(); ++i) {
                    const std::string& param = type->templateParams[i];
                    const double w = width(bold, param);
                    addSpot(Spot::Kind::TemplateParameter, newui::Rect(static_cast<float>(px), nameTop + 4.0f, static_cast<float>(w), nameHeight - 8.0f),
                            box.id, std::string(), param, i);
                    px += w + width(bold, ", ");
                }
            }
            // "<>": the template menu.
            const newui::Rect button(h.right() - kButtonWidth - 4.0f, nameTop + (nameHeight - 18.0f) * 0.5f, kButtonWidth, 18.0f);
            const BLRgba32 buttonColor = type->templateParams.empty() ? muted : toneColor(ExplorerNode::Tone::Template);
            text(ctx, smallFont, button.left() + (button.width() - width(smallFont, "<>")) * 0.5, baselineIn(smallFont, button.top(), button.height()), "<>",
                 boxSelected ? headerText : buttonColor);
            addSpot(Spot::Kind::TemplateButton, button, box.id, std::string(), std::string());
            // The namespace: click the name's prefix to move the class.
            const std::size_t colon = box.name.rfind("::");
            if (colon != std::string::npos && name == box.name) {
                const std::string prefix = box.name.substr(0, colon + 2);
                addSpot(Spot::Kind::Scope, newui::Rect(static_cast<float>(nameX), nameTop + 4.0f, static_cast<float>(width(bold, prefix)), nameHeight - 8.0f),
                        box.id, std::string(), box.name.substr(0, colon));
            }
        }

        for (std::size_t b = 0; b < box.bands.size(); ++b) {
            const Band& band = box.bands[b];
            const newui::Rect& bh = band.header;
            ctx.set_stroke_style(border);
            ctx.set_stroke_width(1.0);
            ctx.stroke_line(bh.left(), bh.top(), bh.right(), bh.top());
            // Chevron: right when folded, down when open.
            const double cx = bh.left() + 10.0;
            const double cy = bh.top() + bh.height() * 0.5;
            ctx.set_stroke_style(muted);
            ctx.set_stroke_width(1.3);
            if (band.folded) {
                ctx.stroke_line(cx - 2.0, cy - 4.0, cx + 2.0, cy);
                ctx.stroke_line(cx + 2.0, cy, cx - 2.0, cy + 4.0);
            } else {
                ctx.stroke_line(cx - 4.0, cy - 2.0, cx, cy + 2.0);
                ctx.stroke_line(cx, cy + 2.0, cx + 4.0, cy - 2.0);
            }
            const std::string label = std::string(accessLabel(band.access));
            text(ctx, smallFont, bh.left() + 20.0, baselineIn(smallFont, bh.top(), bh.height()), label, muted);
            text(ctx, smallFont, bh.left() + 26.0 + width(smallFont, label), baselineIn(smallFont, bh.top(), bh.height()),
                 std::to_string(band.count), muted);
            if (box.state == State::Class) {
                // "+": add a field or method in this band.
                const double px = bh.right() - kPlusWidth * 0.5;
                ctx.set_stroke_style(muted);
                ctx.set_stroke_width(1.2);
                ctx.stroke_line(px - 4.0, cy, px + 4.0, cy);
                ctx.stroke_line(px, cy - 4.0, px, cy + 4.0);
            }
            if (band.folded) {
                continue;
            }
            for (std::size_t i = 0; i < band.rows.size(); ++i) {
                const Row& row = band.rows[i];
                const newui::Rect& rr = row.bounds;
                if (i == band.fieldCount && i > 0) {
                    ctx.set_stroke_style(border);
                    ctx.set_stroke_width(0.6);
                    ctx.stroke_line(rr.left() + 8.0, rr.top() - ClassDiagramModel::kHairline * 0.5, rr.right() - 8.0, rr.top() - ClassDiagramModel::kHairline * 0.5);
                }
                const bool rowSelected = selected && selectedBand_ == b && selectedRow_ == i;
                if (rowSelected) {
                    ctx.set_fill_style(role(UIColorRole::HighlightBackground));
                    ctx.fill_rect(BLRect(rr.left() + 1.0, rr.top(), rr.width() - 2.0, rr.height()));
                }
                const BLRgba32 nameColor = rowSelected ? role(UIColorRole::HighlightText) : row.node.muted ? muted : text1;
                double x = rr.left() + 8.0;
                const ExplorerIcon rowIcon = explorerIconFor(row.node);
                if (!rowIcon.empty()) {
                    const std::string resource = explorerIconPath(rowIcon, UIColorManager::isDarkMode());
                    if (rowIcon.themed) {
                        newui::Item::paintItemIcon(ctx, x, rr.top() + rr.height() * 0.5, resource, 14.0f, 0.0f);
                    } else if (const BLImage* image = tintedIcon(resource, 14, nameColor)) {
                        ctx.blit_image(BLPoint(x, rr.top() + (rr.height() - 14.0) * 0.5), *image);
                    }
                }
                x += 18.0;
                // Badges from the right edge, then the name and the type in what is left.
                double right = rr.right() - 6.0;
                const classmodel::Method* method = nullptr;
                if (type != nullptr && !row.isField && !row.node.muted) {
                    for (const classmodel::Method& m : type->methods) {
                        method = m.id == row.node.symbolId ? &m : method;
                    }
                }
                if (method != nullptr && templates) {
                    // "<>": template <typename U> on the method, or off.
                    const bool isTemplate = !method->templateParams.empty();
                    const newui::Rect toggle(static_cast<float>(right) - kButtonWidth, rr.top(), kButtonWidth, rr.height());
                    text(ctx, smallFont, toggle.left() + (toggle.width() - width(smallFont, "<>")) * 0.5, baselineIn(smallFont, rr.top(), rr.height()), "<>",
                         rowSelected ? nameColor : isTemplate ? toneColor(ExplorerNode::Tone::Template) : muted);
                    addSpot(Spot::Kind::MemberTemplate, toggle, box.id, method->id, isTemplate ? "on" : "");
                    right -= kButtonWidth + 2.0;
                }
                for (std::size_t c = row.node.cells.size(); c-- > 0;) {
                    const std::string& cell = row.node.cells[c];
                    const double w = width(smallFont, cell);
                    if (right - w < x + 40.0) {
                        break;
                    }
                    right -= w;
                    const ExplorerNode::Tone tone = c < row.node.cellTones.size() ? row.node.cellTones[c] : ExplorerNode::Tone::Normal;
                    text(ctx, smallFont, right, baselineIn(smallFont, rr.top(), rr.height()), cell, rowSelected ? nameColor : toneColor(tone));
                    if (row.isField && c + 1 == row.node.cells.size() && types) {
                        // The relationship badge opens the ownership menu.
                        if (const classmodel::Type* type = model_->snapshot().find(box.id)) {
                            for (const classmodel::Field& field : type->fields) {
                                if (field.id == row.node.symbolId && relationBadge(field.classification) == cell) {
                                    addSpot(Spot::Kind::Badge, newui::Rect(float(right - 2.0), rr.top(), float(w + 4.0), rr.height()), box.id, field.id, cell);
                                }
                            }
                        }
                    }
                    right -= 8.0;
                }
                const std::string rowName = fit(ui, row.node.text, right - x);
                text(ctx, ui, x, baselineIn(ui, rr.top(), rr.height()), rowName, nameColor);
                x += width(ui, rowName) + 8.0;
                if (!row.node.detail.empty() && right - x > 20.0) {
                    const std::string detail = fit(mono, row.node.detail, right - x);
                    text(ctx, mono, x, baselineIn(mono, rr.top(), rr.height()), detail,
                         rowSelected ? nameColor : row.node.detailTone == ExplorerNode::Tone::Template ? toneColor(row.node.detailTone) : muted);
                    if (types && type != nullptr && !row.node.muted && (row.isField || method != nullptr)) {
                        // The type (a method's: its return type): click to change it.
                        addSpot(Spot::Kind::Type, newui::Rect(static_cast<float>(x), rr.top(), static_cast<float>(width(mono, detail)), rr.height()),
                                box.id, row.node.symbolId, row.node.detail, 0, row.isField);
                    }
                }
            }
        }
    }


    // --- CL-3d: Add Class in place, templates, types and parameters ---------------------------------------------------

    void ClassDiagramCanvas::addSpot(Spot::Kind kind, const newui::Rect& rect, const std::string& box, const std::string& member,
                                     const std::string& text, std::size_t index, bool isField) const
    {
        Spot s;
        s.kind = kind;
        s.rect = rect;
        s.box = box;
        s.member = member;
        s.text = text;
        s.index = index;
        s.isField = isField;
        spots_.push_back(s);
    }

    const char* ClassDiagramCanvas::spotWord(Spot::Kind kind)
    {
        switch (kind) {
            case Spot::Kind::TemplateButton: return "template button";
            case Spot::Kind::TemplateParameter: return "template parameter";
            case Spot::Kind::MemberTemplate: return "member template";
            case Spot::Kind::Type: return "type";
            case Spot::Kind::ChipType: return "parameter type";
            case Spot::Kind::ChipName: return "parameter name";
            case Spot::Kind::ChipRemove: return "remove parameter";
            case Spot::Kind::ChipAdd: return "add parameter";
            case Spot::Kind::Scope: return "namespace";
            case Spot::Kind::Badge: return "badge";
        }
        return "";
    }

    bool ClassDiagramCanvas::editable(const std::string& boxId) const
    {
        const Box* box = model_->box(boxId);
        return box != nullptr && box->state == State::Class && backendFor(boxId) != nullptr;
    }

    bool ClassDiagramCanvas::supports(const std::string& boxId, MemberEditRequest::Op op) const
    {
        return editable(boxId) && backendFor(boxId)->supports(op);
    }

    bool ClassDiagramCanvas::clickSpot(const newui::Point& local)
    {
        pendingType_ = Spot();
        pendingTypeSet_ = false;
        const newui::Point d = toDiagram(local);
        for (std::size_t i = spots_.size(); i-- > 0;) {
            const Spot s = spots_[i];
            if (!inside(s.rect, d)) {
                continue;
            }
            if (s.kind == Spot::Kind::Type) {
                // A type is the row's own press (select, drag, F2); clicked again on the selected row, it edits.
                const Row* row = selectedBand_ == npos ? nullptr : rowAt(selectedId_, selectedBand_, selectedRow_);
                if (row != nullptr && selectedId_ == s.box && row->node.symbolId == s.member) {
                    pendingType_ = s;
                    pendingTypeSet_ = true;
                }
                return false;
            }
            return activateSpot(s);
        }
        return false;
    }

    void ClassDiagramCanvas::cancelTypeClick()
    {
        if (typeTimer_ != newui::RunLoop::kInvalidTimerHandle) {
            newui::RunLoop::current().cancelDelayed(typeTimer_);
            typeTimer_ = newui::RunLoop::kInvalidTimerHandle;
        }
    }

    bool ClassDiagramCanvas::activateSpot(const Spot& s)
    {
        {
            switch (s.kind) {
                case Spot::Kind::TemplateButton:
                    select(s.box);
                    newui::RunLoop::current().post(this, [this, s]() { showTemplateMenu(s.box); });   // after the press
                    return true;
                case Spot::Kind::Badge:
                    newui::RunLoop::current().post(this, [this, s]() { showOwnershipMenu(s.box, s.member); });
                    return true;
                case Spot::Kind::TemplateParameter:
                    select(s.box);
                    inlineBox_ = s.box;
                    inlineText_ = s.text;
                    beginInlineAt(Inline::TemplateParameter, s.rect, s.text, false);
                    return true;
                case Spot::Kind::MemberTemplate: {
                    MemberEditRequest r;
                    r.op = MemberEditRequest::Op::MemberTemplate;
                    r.classId = s.box;
                    r.memberId = s.member;
                    r.on = s.text.empty();
                    r.text = "typename " + freeLetter(s.box, false, s.member);
                    requestEdit(r);
                    return true;
                }
                case Spot::Kind::Type: {
                    inlineBox_ = s.box;
                    inlineMember_ = s.member;
                    inlineIndex_ = s.isField ? 1 : 0;   // 1: a field's type, 0: a method's return type
                    std::string current;
                    onMemberTextWanted.syncCallFirst(*this, s.box, s.member, s.isField ? MemberText::FieldType : MemberText::ReturnType, current);
                    if (current.empty()) {
                        return false;   // no return type (a constructor): the row's own click
                    }
                    inlineText_ = current;
                    beginInlineAt(Inline::Type, s.rect, current, true);
                    return true;
                }
                case Spot::Kind::ChipType:
                case Spot::Kind::ChipName:
                    inlineBox_ = s.box;
                    inlineMember_ = s.member;
                    inlineIndex_ = s.index;
                    inlineText_ = s.text;
                    beginInlineAt(s.kind == Spot::Kind::ChipType ? Inline::ParameterType : Inline::ParameterName, s.rect, s.text,
                                  s.kind == Spot::Kind::ChipType);
                    return true;
                case Spot::Kind::ChipRemove: {
                    MemberEditRequest r;
                    r.op = MemberEditRequest::Op::Signature;
                    r.classId = s.box;
                    r.memberId = s.member;
                    for (std::size_t k = 0; k < chips_.size(); ++k) {
                        if (k != s.index) {
                            MemberEditParameter p;
                            p.from = static_cast<int>(k);
                            r.parameters.push_back(p);
                        }
                    }
                    requestEdit(r);
                    return true;
                }
                case Spot::Kind::ChipAdd:
                    inlineBox_ = s.box;
                    inlineMember_ = s.member;
                    beginInlineAt(Inline::ParameterAdd, newui::Rect(s.rect.left(), s.rect.top(), 180.0f, s.rect.height()), std::string(), false);
                    return true;
                case Spot::Kind::Scope:
                    inlineBox_ = s.box;
                    inlineText_ = s.text;
                    if (s.box.empty()) {
                        // The draft's: it is chosen, then the name is typed again.
                        beginInlineAt(Inline::DraftScope, newui::Rect(s.rect.left(), s.rect.top(), 160.0f, s.rect.height()), s.text, false, true);
                    } else {
                        beginInlineAt(Inline::Scope, s.rect, s.text, false);
                    }
                    return true;
            }
        }
        return false;
    }

    // --- relationships (CL-4) --------------------------------------------------------------------------------------------

    bool ClassDiagramCanvas::onEdge(const newui::Point& local, std::string& boxId) const
    {
        const newui::Point d = toDiagram(local);
        const std::vector<Box>& boxes = model_->boxes();
        for (std::size_t i = boxes.size(); i-- > 0;) {
            const newui::Rect& b = boxes[i].bounds;
            const newui::Rect grip(b.left() - kEdgeGrip, b.top() - kEdgeGrip, b.width() + kEdgeGrip * 2.0f, b.height() + kEdgeGrip * 2.0f);
            if (inside(grip, d) && !inside(b, d) && supports(boxes[i].id, MemberEditRequest::Op::AddRelationship)) {
                boxId = boxes[i].id;
                return true;
            }
        }
        return false;
    }

    std::string ClassDiagramCanvas::boxUnder(const newui::Point& local, const std::string& except) const
    {
        const newui::Point d = toDiagram(local);
        const std::vector<Box>& boxes = model_->boxes();
        for (std::size_t i = boxes.size(); i-- > 0;) {
            if (boxes[i].id != except && inside(boxes[i].bounds, d) && boxes[i].state == State::Class && !boxes[i].pending) {
                return boxes[i].id;
            }
        }
        return std::string();
    }

    void ClassDiagramCanvas::paintLink(BLContext& ctx) const
    {
        const Box* target = linkOver_.empty() ? nullptr : model_->box(linkOver_);
        if (target != nullptr && (drag_ == Drag::Link || drag_ == Drag::Box)) {
            ctx.set_stroke_style(role(UIColorRole::HighlightBackground));
            ctx.set_stroke_width(2.5);
            ctx.stroke_rect(BLRect(target->bounds.left() - 2.0, target->bounds.top() - 2.0, target->bounds.width() + 4.0, target->bounds.height() + 4.0));
        }
        const Box* from = linkFrom_.empty() ? nullptr : model_->box(linkFrom_);
        if (drag_ != Drag::Link || from == nullptr) {
            return;
        }
        const newui::Point to = target != nullptr ? edgeEnd(*target, centerOf(from->bounds)) : toDiagram(linkAt_);
        const newui::Point a = edgeEnd(*from, to);
        const BLRgba32 accent = role(UIColorRole::HighlightBackground);   // the selection colour: what is being drawn
        ctx.set_stroke_style(accent);
        ctx.set_stroke_width(1.6);
        strokeLine(ctx, a, to, true);
        drawHead(ctx, to, a, Head::Arrow, accent, accent);
    }

    newui::Rect ClassDiagramCanvas::addButton() const
    {
        const newui::Rect bounds = getClientBounds();
        return newui::Rect(bounds.width() - kAddButtonMargin - kAddButtonSize, kAddButtonMargin, kAddButtonSize, kAddButtonSize);
    }

    void ClassDiagramCanvas::paintAddButton(BLContext& ctx) const
    {
        const newui::Rect r = addButton();
        const double cx = r.left() + r.width() * 0.5;
        const double cy = r.top() + r.height() * 0.5;
        const double radius = r.width() * 0.5;
        ctx.set_fill_style(role(addHover_ ? UIColorRole::HighlightBackground : UIColorRole::ControlBackground));
        ctx.fill_circle(BLCircle(cx, cy, radius));
        ctx.set_stroke_style(role(UIColorRole::ControlBorder));
        ctx.set_stroke_width(1.0);
        ctx.stroke_circle(BLCircle(cx, cy, radius - 0.5));
        const double arm = radius * 0.45;
        ctx.set_stroke_style(role(addHover_ ? UIColorRole::HighlightText : UIColorRole::ControlText));
        ctx.set_stroke_width(2.0);
        ctx.stroke_line(cx - arm, cy, cx + arm, cy);
        ctx.stroke_line(cx, cy - arm, cx, cy + arm);
    }

    newui::Rect ClassDiagramCanvas::choiceRect() const
    {
        return newui::Rect(dropPoint_.x, dropPoint_.y, 170.0f, 18.0f);
    }

    std::string ClassDiagramCanvas::relationDefaultName() const
    {
        const classmodel::Type* to = model_->snapshot().find(relationTo_);
        if (to == nullptr) {
            return std::string();
        }
        const bool many = relationKind_ == "has-many-owned" || relationKind_ == "has-many-value" || relationKind_ == "refers-many" ||
                          relationKind_ == "keyed";
        return cpptools_codegen::relationFieldName(to->name, many);
    }

    bool ClassDiagramCanvas::showMenu(newui::MenuItem& menu, bool firstHighlighted)
    {
        const newui::RootView* root = rootView();
        if (root == nullptr) {
            return false;
        }
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu contextMenu;
        contextMenu.setFirstHighlighted(firstHighlighted);
        return contextMenu.show(root->windowHandle(), menu, at.x, at.y);
    }

    void ClassDiagramCanvas::showRelationChooser(const std::string& fromId, const std::string& toId)
    {
        namespace cg = cpptools_codegen;
        const classmodel::Type* from = model_->snapshot().find(fromId);
        const classmodel::Type* to = model_->snapshot().find(toId);
        if (from == nullptr || to == nullptr || from->language != to->language || !supports(fromId, MemberEditRequest::Op::AddRelationship)) {
            return;
        }
        const std::string spelled = CppClassEditBackend::spelledName(*from, *to);
        const bool component = CppClassEditBackend::componentClass(model_->snapshot(), *to);
        auto* menu = createOwned<newui::MenuItem>();
        struct Choice
        {
            const char* label;
            const char* kind;
            cg::RelationChoice choice;
        };
        static const Choice choices[] = {
            { "Has one (&owned)", "has-one-owned", cg::RelationChoice::HasOneOwned },
            { "Has one (by &value)", "has-one-value", cg::RelationChoice::HasOneValue },
            { "Has &many (owned)", "has-many-owned", cg::RelationChoice::HasManyOwned },
            { "Has many (b&y value)", "has-many-value", cg::RelationChoice::HasManyValue },
            { "&Keyed collection", "keyed", cg::RelationChoice::Keyed },
            { "&Refers to one", "refers-one", cg::RelationChoice::RefersOne },
            { "Refers to ma&ny", "refers-many", cg::RelationChoice::RefersMany },
            { "&Shares", "shares", cg::RelationChoice::Shares },
            { "&Weak", "weak", cg::RelationChoice::Weak },
            { "&Inherits from", "inherits", cg::RelationChoice::Inherits },
        };
        for (const Choice& c : choices) {
            std::string shows;
            if (c.choice == cg::RelationChoice::Inherits) {
                shows = ": public " + spelled;
            } else {
                const cg::RelationShape shape = cg::shapeForChoice(c.choice, spelled, c.choice == cg::RelationChoice::Keyed ? "Key" : "", component);
                const bool many = shape.count == cg::Count::Many || shape.count == cg::Count::Keyed;
                shows = cg::relationType(shape) + " " + cg::relationFieldName(spelled, many);
            }
            newui::MenuItem* entry = menu->addChild(new newui::MenuItem(std::string(c.label) + "\t" + shows));
            const std::string kind = c.kind;
            entry->onClick.add([this, kind, fromId, toId](newui::MenuItem&) {
                newui::RunLoop::current().post(this, [this, kind, fromId, toId]() {
                    relationFrom_ = fromId;
                    relationTo_ = toId;
                    relationKind_ = kind;
                    relationKey_.clear();
                    if (kind == "inherits") {
                        MemberEditRequest r;
                        r.op = MemberEditRequest::Op::AddBase;
                        r.classId = fromId;
                        r.nearClassId = toId;
                        r.access = classmodel::Access::Public;
                        requestEdit(r);
                    } else if (kind == "keyed") {
                        beginInlineAt(Inline::RelationKey, choiceRect(), "std::string", false, true);
                    } else {
                        beginInlineAt(Inline::RelationName, choiceRect(), relationDefaultName(), false, true);
                    }
                });
                return newui::SyncReturn::Handled;
            });
        }
        showMenu(*menu, true);
        menu->free();
    }

    void ClassDiagramCanvas::showTransferChooser(const std::string& fromId, const std::string& memberId, const std::string& toId)
    {
        namespace cg = cpptools_codegen;
        const ClassSnapshot& classes = model_->snapshot();
        const classmodel::Type* from = classes.find(fromId);
        const classmodel::Type* to = classes.find(toId);
        if (from == nullptr || to == nullptr || from->language != to->language || !supports(fromId, MemberEditRequest::Op::TransferMember)) {
            return;
        }
        std::string name;
        for (const classmodel::Field& f : from->fields) {
            name = f.id == memberId ? f.name : name;
        }
        for (const classmodel::Method& m : from->methods) {
            name = m.id == memberId ? m.name : name;
        }
        const std::string spelled = CppClassEditBackend::spelledName(*from, *to);
        // A field of `from` holding one `to` (the rule table's reading, else its type): a move reaches it through that.
        std::string via;
        for (const classmodel::Field& f : from->fields) {
            cg::RelationShape shape;
            const classmodel::Classification& c = f.classification;
            const bool classified = c.role == classmodel::Classification::Role::Relation && c.targetId == to->id &&
                                    (c.multiplicity == classmodel::Multiplicity::One || c.multiplicity == classmodel::Multiplicity::Optional);
            const bool typed = cg::relationShapeOf(f.type.spelling, shape) && (shape.count == cg::Count::One || shape.count == cg::Count::Optional) &&
                               shape.ownership != cg::Ownership::Weak && (shape.target == to->name || shape.target == spelled);
            if (via.empty() && !f.isStatic && f.id != memberId && (classified || typed)) {
                via = f.name;
            }
        }
        auto* menu = createOwned<newui::MenuItem>();
        auto add = [this, menu, fromId, memberId, toId](const std::string& label, const std::string& how) {
            newui::MenuItem* entry = menu->addChild(new newui::MenuItem(label));
            entry->onClick.add([this, how, fromId, memberId, toId](newui::MenuItem&) {
                MemberEditRequest r;
                r.op = MemberEditRequest::Op::TransferMember;
                r.classId = fromId;
                r.memberId = memberId;
                r.nearClassId = toId;
                r.text = how;
                requestEdit(r);
                return newui::SyncReturn::Handled;
            });
        };
        if (CppClassEditBackend::derives(classes, *from, *to)) {
            add("Pull &up to " + to->name, "pull");
        }
        if (CppClassEditBackend::derives(classes, *to, *from)) {
            add("Push &down to " + to->name, "push");
        }
        if (!via.empty()) {
            add("&Move to " + to->name + "\tuses become " + via + "->" + name, "move");
        } else {
            // No way there yet: the second step asks what relationship to add (§5.3's kinds), and adds that field too.
            newui::MenuItem* step = menu->addChild(new newui::MenuItem("&Move to " + to->name + "...\tadds a field to reach it"));
            step->onClick.add([this, fromId, memberId, toId, spelled](newui::MenuItem&) {
                newui::RunLoop::current().post(this, [this, fromId, memberId, toId, spelled]() {
                    const classmodel::Type* target = model_->snapshot().find(toId);
                    if (target == nullptr) {
                        return;
                    }
                    auto* second = createOwned<newui::MenuItem>();
                    second->addChild(new newui::MenuItem("Reach " + target->name + " through:"))->state().setEnabled(false);
                    const std::pair<const char*, cg::Ownership> owners[] = {
                        { "Owns by &value", cg::Ownership::Value }, { "&Owns (unique_ptr)", cg::Ownership::Unique },
                        { "&Shares", cg::Ownership::Shared }, { "&Refers", cg::Ownership::Refers },
                    };
                    const bool component = CppClassEditBackend::componentClass(model_->snapshot(), *target);
                    for (const auto& o : owners) {
                        cg::RelationShape shape;
                        shape.target = spelled;
                        shape.ownership = o.second;
                        shape.component = component && o.second == cg::Ownership::Unique;
                        const std::string declaration = cg::relationType(shape) + " " + cg::relationFieldName(spelled, false);
                        newui::MenuItem* entry = second->addChild(new newui::MenuItem(std::string(o.first) + "\t" + declaration));
                        entry->onClick.add([this, declaration, fromId, memberId, toId](newui::MenuItem&) {
                            MemberEditRequest r;
                            r.op = MemberEditRequest::Op::TransferMember;
                            r.classId = fromId;
                            r.memberId = memberId;
                            r.nearClassId = toId;
                            r.text = "move";
                            r.text2 = declaration;
                            requestEdit(r);
                            return newui::SyncReturn::Handled;
                        });
                    }
                    showMenu(*second, false);
                    second->free();
                });
                return newui::SyncReturn::Handled;
            });
        }
        add("&Copy to " + to->name, "copy");
        showMenu(*menu, true);
        menu->free();
    }

    void ClassDiagramCanvas::showOwnershipMenu(const std::string& boxId, const std::string& memberId)
    {
        if (!supports(boxId, MemberEditRequest::Op::FieldType)) {
            return;
        }
        MemberMenuPlace place;
        place.classId = boxId;
        place.memberId = memberId;
        auto* menu = createOwned<newui::MenuItem>();
        const bool any = addOwnershipItems(*menu, model_->snapshot(), place, [this](const MemberEditAction& action) {
            newui::RunLoop::current().post(this, [this, action]() { runAction(action); });   // after the menu has closed
        });
        if (any) {
            showMenu(*menu, false);
        }
        menu->free();
    }

    std::string ClassDiagramCanvas::freeLetter(const std::string& boxId, bool value, const std::string& memberId) const
    {
        std::vector<std::string> taken;
        if (const classmodel::Type* type = model_->snapshot().find(boxId)) {
            taken = type->templateParams;
            for (const classmodel::Method& m : type->methods) {
                if (m.id == memberId) {
                    taken.insert(taken.end(), m.templateParams.begin(), m.templateParams.end());
                }
            }
        }
        const char* letters = value ? "NMKLPQ" : (memberId.empty() ? "TUVWXYZ" : "UVWXYZT");
        for (const char* c = letters; *c != '\0'; ++c) {
            const std::string name(1, *c);
            if (std::find(taken.begin(), taken.end(), name) == taken.end()) {
                return name;
            }
        }
        return value ? "N" + std::to_string(taken.size()) : "T" + std::to_string(taken.size());
    }

    void ClassDiagramCanvas::showTemplateMenu(const std::string& boxId)
    {
        const newui::RootView* root = rootView();
        const classmodel::Type* type = model_->snapshot().find(boxId);
        if (root == nullptr || type == nullptr) {
            return;
        }
        auto* menu = createOwned<newui::MenuItem>();
        const std::string name = type->qualifiedName;
        auto add = [this, menu](const std::string& label, bool enabled, std::function<void()> command) {
            newui::MenuItem* entry = menu->addChild(new newui::MenuItem(label));
            entry->state().setEnabled(enabled);
            entry->onClick.add([this, command](newui::MenuItem&) {
                newui::RunLoop::current().post(this, command);   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        };
        const auto addParameter = [this, boxId, name](bool value) {
            const std::string letter = freeLetter(boxId, value);
            MemberEditRequest r;
            r.op = MemberEditRequest::Op::TemplateParameter;
            r.classId = boxId;
            r.text = (value ? "int " : "typename ") + letter;
            std::string error;
            onMemberEditNow.syncCallFirst(*this, r, error);
            if (error.empty()) {
                pendingBox_ = name;        // its name is selected for typing once the box shows it
                pendingParameter_ = letter;
            }
        };
        add("Add &type parameter\ttypename " + freeLetter(boxId, false), true, [addParameter]() { addParameter(false); });
        add("Add &value parameter\tint " + freeLetter(boxId, true), true, [addParameter]() { addParameter(true); });
        menu->addChild(new newui::MenuItem("-"))->setSeparator(true);
        add("&Not a template", !type->templateParams.empty(), [this, boxId]() {
            MemberEditRequest r;
            r.op = MemberEditRequest::Op::NotTemplate;
            r.classId = boxId;
            requestEdit(r);
        });
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu contextMenu;
        contextMenu.show(root->windowHandle(), *menu, at.x, at.y);
        menu->free();
    }

    // --- the in-place editor --------------------------------------------------------------------------------------------

    void ClassDiagramCanvas::ensureInline()
    {
        if (inline_ != nullptr) {
            return;
        }
        inline_ = new InlineEditField();
        addChild(inline_);
        connect(inline_->onCommitted, [this](InlineEditField&, const std::string& text) {
            inlineCommitted(text);
            return newui::SyncReturn::Handled;
        });
        connect(inline_->onCancelled, [this](InlineEditField&) {
            inlineCancelled();
            return newui::SyncReturn::Handled;
        });
        connect(inline_->onCompletionsWanted, [this](InlineEditField&, const std::string& typed, std::vector<std::string>& out) {
            out = inlineKind_ == Inline::Member ? typeCompletions(model_->snapshot(), typed, InlineEditField::kMaxCompletions) : typeOffers(typed);
            return newui::SyncReturn::Handled;
        });
    }

    void ClassDiagramCanvas::beginInlineAt(Inline kind, const newui::Rect& over, const std::string& text, bool completes, bool commitsUnchanged)
    {
        ensureInline();
        inlineKind_ = kind;
        inlineOver_ = over;
        reveal(over);
        newui::Rect local = toLocal(over);
        const float minHeight = InlineEditField::kRowHeight + 2.0f;
        if (local.height() < minHeight) {
            local = newui::Rect(local.left(), local.top() - (minHeight - local.height()) * 0.5f, local.width(), minHeight);
        }
        inline_->begin(local, text, completes, commitsUnchanged);
    }

    void ClassDiagramCanvas::inlineCancelled()
    {
        if (inlineKind_ == Inline::DraftName || inlineKind_ == Inline::DraftScope) {
            cancelDraft();   // never named: it goes, and nothing is written
            pendingLinkFrom_.clear();
        }
        if (inlineKind_ == Inline::RelationKey || inlineKind_ == Inline::RelationName) {
            relationKind_.clear();
        }
    }

    void ClassDiagramCanvas::tryEdit(const MemberEditRequest& request, const std::string& text)
    {
        const Inline kind = inlineKind_;
        const newui::Rect over = inlineOver_;
        // Not from inside the key press: the edit may open tabs.
        newui::RunLoop::current().post(this, [this, request, text, kind, over]() {
            std::string error;
            if (onMemberEditNow.empty()) {
                onMemberEdit(*this, request);
                return;
            }
            onMemberEditNow.syncCallFirst(*this, request, error);
            if (!error.empty()) {
                beginInlineAt(kind, over, text, kind == Inline::Type || kind == Inline::ParameterType);
                inline_->showError(error);
                return;
            }
            if (request.op == MemberEditRequest::Op::MoveNamespace) {
                // The box follows the class to its new name.
                if (const Box* box = model_->box(request.classId)) {
                    const std::size_t colon = box->name.rfind("::");
                    const std::string last = colon == std::string::npos ? box->name : box->name.substr(colon + 2);
                    model_->follow(request.classId, request.text.empty() ? last : request.text + "::" + last);
                }
            }
        });
    }

    namespace
    {
        const char* const kNewParameter = "New template parameter ";

        // "New template parameter X" taken from the list: X; else "".
        std::string newParameterIn(const std::string& text)
        {
            const std::string prefix = kNewParameter;
            return text.rfind(prefix, 0) == 0 ? text.substr(prefix.size()) : std::string();
        }

        std::string trimmedText(const std::string& s)
        {
            std::size_t a = 0;
            std::size_t b = s.size();
            while (a < b && (s[a] == ' ' || s[a] == '\t')) {
                ++a;
            }
            while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) {
                --b;
            }
            return s.substr(a, b - a);
        }

        bool identifierText(const std::string& s)
        {
            if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) != 0 || s[0] == '_')) {
                return false;
            }
            for (char c : s) {
                if (std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '_') {
                    return false;
                }
            }
            return true;
        }
    }

    void ClassDiagramCanvas::inlineCommitted(const std::string& typed)
    {
        const std::string text = trimmedText(typed);
        switch (inlineKind_) {
            case Inline::Member: {
                MemberEditRequest request = inlineRequest_;
                request.text = typed;
                requestEdit(request);
                return;
            }
            case Inline::DraftName: {
                MemberEditRequest r;
                r.op = MemberEditRequest::Op::NewClass;
                r.text = text;
                r.scope = draft_.scope;
                r.nearClassId = draft_.besideId;
                const Inline kind = inlineKind_;
                const newui::Rect over = inlineOver_;
                newui::RunLoop::current().post(this, [this, r, text, kind, over]() {
                    std::string error;
                    onMemberEditNow.syncCallFirst(*this, r, error);
                    if (!error.empty() || onMemberEditNow.empty()) {
                        beginInlineAt(kind, over, text, false, true);
                        inline_->showError(onMemberEditNow.empty() ? std::string("classes can't be added here") : error);
                        return;
                    }
                    const std::string qualified = r.scope.empty() ? r.text : r.scope + "::" + r.text;
                    const std::string id = CppClassEditBackend::newClassId(r.scope, r.text, std::string());
                    const newui::Point at = draft_.at;
                    draft_ = Draft();
                    model_->addPending(id, qualified, at);
                    select(id);
                    if (!pendingLinkFrom_.empty()) {
                        pendingLinkTo_ = id;   // drawn to here: the chooser once it shows
                    }
                });
                return;
            }
            case Inline::RelationKey: {
                relationKey_ = text.empty() ? std::string("std::string") : text;
                const std::string name = relationDefaultName();
                newui::RunLoop::current().post(this, [this, name]() { beginInlineAt(Inline::RelationName, choiceRect(), name, false, true); });
                return;
            }
            case Inline::RelationName: {
                MemberEditRequest r;
                r.op = MemberEditRequest::Op::AddRelationship;
                r.classId = relationFrom_;
                r.nearClassId = relationTo_;
                r.text = relationKind_;
                r.text2 = text;
                r.scope = relationKey_;
                r.access = classmodel::Access::Private;
                tryEdit(r, text);
                return;
            }
            case Inline::DraftScope:
                draft_.scope = text == "(global)" ? std::string() : text;
                newui::RunLoop::current().post(this, [this]() {
                    if (draft_.active) {
                        beginInlineAt(Inline::DraftName, draftName(), "NewClass", false, true);
                    }
                });
                return;
            case Inline::TemplateParameter: {
                MemberEditRequest r;
                r.op = MemberEditRequest::Op::RenameTemplateParameter;
                r.classId = inlineBox_;
                r.text2 = inlineText_;
                r.text = text;
                tryEdit(r, text);
                return;
            }
            case Inline::Type: {
                MemberEditRequest r;
                r.op = inlineIndex_ == 1 ? MemberEditRequest::Op::FieldType : MemberEditRequest::Op::ReturnType;
                r.classId = inlineBox_;
                r.memberId = inlineMember_;
                const std::string added = newParameterIn(text);
                r.text = added.empty() ? text : added;
                r.addTemplateParameter = added.empty() ? std::string() : "typename " + added;
                tryEdit(r, text);
                return;
            }
            case Inline::ParameterType:
            case Inline::ParameterName: {
                if (inlineIndex_ >= chips_.size()) {
                    return;
                }
                MemberEditRequest r;
                r.classId = inlineBox_;
                r.memberId = inlineMember_;
                if (inlineKind_ == Inline::ParameterName) {
                    r.op = MemberEditRequest::Op::RenameParameter;
                    r.index = inlineIndex_;
                    r.text = text;
                } else {
                    r.op = MemberEditRequest::Op::Signature;
                    const std::string added = newParameterIn(text);
                    const std::string type = added.empty() ? text : added;
                    r.addTemplateParameter = added.empty() ? std::string() : "typename " + added;
                    for (std::size_t k = 0; k < chips_.size(); ++k) {
                        MemberEditParameter p;
                        p.from = static_cast<int>(k);
                        if (k == inlineIndex_) {
                            p.declaration = type + (chips_[k].name.empty() ? std::string() : " " + chips_[k].name);
                        }
                        r.parameters.push_back(p);
                    }
                }
                tryEdit(r, text);
                return;
            }
            case Inline::ParameterAdd: {
                const Parameter p = splitParameter(text);
                const newui::Rect over = inlineOver_;
                const auto refuse = [this, over, text](const std::string& why) {
                    newui::RunLoop::current().post(this, [this, over, text, why]() {
                        beginInlineAt(Inline::ParameterAdd, over, text, false);
                        inline_->showError(why);
                    });
                };
                if (p.type.empty() || p.name.empty()) {
                    refuse("Type a parameter: double scale = 1.0");
                    return;
                }
                if (!chips_.empty() && !chips_.back().defaultValue.empty() && p.defaultValue.empty()) {
                    refuse("It comes after a parameter with a default, so it needs one too.");
                    return;
                }
                MemberEditRequest r;
                r.op = MemberEditRequest::Op::Signature;
                r.classId = inlineBox_;
                r.memberId = inlineMember_;
                r.callsMayFail = true;
                for (std::size_t k = 0; k < chips_.size(); ++k) {
                    MemberEditParameter kept;
                    kept.from = static_cast<int>(k);
                    r.parameters.push_back(kept);
                }
                MemberEditParameter added;
                added.declaration = p.type + " " + p.name;
                added.defaultValue = p.defaultValue;
                r.parameters.push_back(added);
                tryEdit(r, text);
                return;
            }
            case Inline::Scope: {
                MemberEditRequest r;
                r.op = MemberEditRequest::Op::MoveNamespace;
                r.classId = inlineBox_;
                r.text = text == "(global)" ? std::string() : text;
                tryEdit(r, text);
                return;
            }
        }
    }

    std::vector<std::string> ClassDiagramCanvas::typeOffers(const std::string& typed) const
    {
        // The class's template parameters, the member template's own, a new one, then the project's classes and the
        // common types: narrowed by what is typed.
        std::vector<std::string> out;
        const classmodel::Type* type = model_->snapshot().find(inlineBox_);
        // The type as it was (nothing typed yet) offers everything.
        const std::string name = trimmedText(typed) == trimmedText(inlineText_) ? std::string() : trimmedText(typed);
        const std::string word = newui::toLowerCase(name);
        const auto matches = [&word](const std::string& name) {
            return word.empty() || newui::toLowerCase(name).rfind(word, 0) == 0;
        };
        std::vector<std::string> known;
        if (type != nullptr) {
            for (const std::string& p : type->templateParams) {
                known.push_back(p);
                if (matches(p)) {
                    out.push_back(p);
                }
            }
            for (const classmodel::Method& m : type->methods) {
                if (m.id != inlineMember_) {
                    continue;
                }
                for (const std::string& p : m.templateParams) {
                    known.push_back(p);
                    if (matches(p)) {
                        out.push_back(p);
                    }
                }
            }
        }
        if (name.empty()) {
            out.push_back(kNewParameter + freeLetter(inlineBox_, false));
        } else if (identifierText(name) && std::find(known.begin(), known.end(), name) == known.end() &&
                   model_->snapshot().findByName(name) == nullptr) {
            out.push_back(kNewParameter + name);
        }
        if (name.empty()) {
            for (const char* common : { "int", "double", "bool", "std::size_t", "std::string" }) {
                out.push_back(common);
            }
        } else {
            for (const std::string& t : typeCompletions(model_->snapshot(), typed, InlineEditField::kMaxCompletions)) {
                out.push_back(t);
            }
        }
        if (out.size() > InlineEditField::kMaxCompletions) {
            out.resize(InlineEditField::kMaxCompletions);
        }
        return out;
    }

    // --- Add Class ------------------------------------------------------------------------------------------------------

    std::string ClassDiagramCanvas::scopeNear(const newui::Point& at, std::string& nearId) const
    {
        float best = -1.0f;
        std::string scope;
        for (const Box& box : model_->boxes()) {
            if (box.state != State::Class) {
                continue;
            }
            const newui::Point c = centerOf(box.bounds);
            const float d = (c.x - at.x) * (c.x - at.x) + (c.y - at.y) * (c.y - at.y);
            if (best < 0.0f || d < best) {
                best = d;
                nearId = box.id;
                const std::size_t colon = box.name.rfind("::");
                scope = colon == std::string::npos ? std::string() : box.name.substr(0, colon);
            }
        }
        return scope;
    }

    void ClassDiagramCanvas::beginAddClass(std::optional<newui::Point> at)
    {
        newui::Point where;
        if (at.has_value()) {
            where = *at;
        } else if (const Box* box = selectedId_.empty() ? nullptr : model_->box(selectedId_)) {
            where = newui::Point(box->bounds.right() + 40.0f, box->bounds.top());
        } else {
            const newui::Rect bounds = getClientBounds();
            const newui::Point middle = toDiagram(newui::Point(bounds.width() * 0.5f, bounds.height() * 0.5f));
            where = newui::Point(middle.x - kDraftWidth * 0.5f, middle.y - kDraftHeight * 0.5f);
        }
        draft_ = Draft();
        draft_.active = true;
        draft_.at = newui::Point(std::round(where.x), std::round(where.y));
        draft_.scope = scopeNear(centerOf(draftBounds()), draft_.besideId);
        select(std::string());
        beginInlineAt(Inline::DraftName, draftName(), "NewClass", false, true);
        repaint();
    }

    void ClassDiagramCanvas::cancelDraft()
    {
        draft_ = Draft();
        repaint();
    }

    newui::Rect ClassDiagramCanvas::draftBounds() const
    {
        return newui::Rect(draft_.at.x, draft_.at.y, kDraftWidth, kDraftHeight);
    }

    newui::Rect ClassDiagramCanvas::draftScope() const
    {
        return newui::Rect(draft_.at.x + 12.0f, draft_.at.y + 6.0f, kDraftWidth - 24.0f, kScopeHeight);
    }

    newui::Rect ClassDiagramCanvas::draftName() const
    {
        return newui::Rect(draft_.at.x + 12.0f, draft_.at.y + 8.0f + kScopeHeight, kDraftWidth - 24.0f, 22.0f);
    }

    void ClassDiagramCanvas::paintDraft(BLContext& ctx) const
    {
        if (!draft_.active) {
            return;
        }
        const newui::Rect r = draftBounds();
        ctx.set_fill_style(role(UIColorRole::ControlBackground));
        ctx.fill_round_rect(BLRoundRect(r.left(), r.top(), r.width(), r.height(), 6.0, 6.0));
        ctx.set_stroke_style(role(UIColorRole::LinkText));
        ctx.set_stroke_width(1.4);
        const newui::Point corners[4] = { newui::Point(r.left(), r.top()), newui::Point(r.right(), r.top()),
                                          newui::Point(r.right(), r.bottom()), newui::Point(r.left(), r.bottom()) };
        for (int i = 0; i < 4; ++i) {
            strokeLine(ctx, corners[i], corners[(i + 1) % 4], true);
        }
        BLFont* tiny = smallFont_.blFont();
        const newui::Rect s = draftScope();
        const std::string label = draft_.scope.empty() ? "(global)" : draft_.scope + "::";
        text(ctx, tiny, s.left(), baselineIn(tiny, s.top(), s.height()), label, role(UIColorRole::DisabledText));
        addSpot(Spot::Kind::Scope, newui::Rect(s.left(), s.top(), static_cast<float>(width(tiny, label)) + 4.0f, s.height()),
                std::string(), std::string(), draft_.scope.empty() ? "(global)" : draft_.scope);
    }

    // --- parameter chips ------------------------------------------------------------------------------------------------

    ClassDiagramCanvas::Parameter ClassDiagramCanvas::splitParameter(const std::string& written)
    {
        Parameter p;
        p.written = trimmedText(written);
        std::string decl = p.written;
        int depth = 0;
        for (std::size_t i = 0; i < decl.size(); ++i) {
            const char c = decl[i];
            if (c == '<' || c == '(' || c == '[' || c == '{') {
                ++depth;
            } else if (c == '>' || c == ')' || c == ']' || c == '}') {
                --depth;
            } else if (c == '=' && depth == 0) {
                p.defaultValue = trimmedText(decl.substr(i + 1));
                decl = trimmedText(decl.substr(0, i));
                break;
            }
        }
        std::size_t end = decl.size();
        std::size_t start = end;
        while (start > 0 && (std::isalnum(static_cast<unsigned char>(decl[start - 1])) != 0 || decl[start - 1] == '_')) {
            --start;
        }
        const std::string last = decl.substr(start, end - start);
        const std::string rest = trimmedText(decl.substr(0, start));
        static const char* const words[] = { "int", "double", "float", "bool", "char", "long", "short", "unsigned", "signed", "void", "auto" };
        bool keyword = false;
        for (const char* w : words) {
            keyword = keyword || last == w;
        }
        const bool qualified = start >= 2 && decl.compare(start - 2, 2, "::") == 0;
        if (!rest.empty() && identifierText(last) && !keyword && !qualified) {
            p.name = last;
            p.type = rest;
        } else {
            p.type = decl;
        }
        return p;
    }

    void ClassDiagramCanvas::readChips()
    {
        const Row* row = selectedBand_ == npos ? nullptr : rowAt(selectedId_, selectedBand_, selectedRow_);
        const std::string member = row != nullptr && !row->isField && !row->node.muted ? row->node.symbolId : std::string();
        chips_.clear();
        chipsFor_ = member;
        if (member.empty() || !supports(selectedId_, MemberEditRequest::Op::Signature)) {
            return;
        }
        std::string written;
        onMemberTextWanted.syncCallFirst(*this, selectedId_, member, MemberText::Parameters, written);
        std::size_t from = 0;
        while (from < written.size()) {
            std::size_t to = written.find('\n', from);
            if (to == std::string::npos) {
                to = written.size();
            }
            if (to > from) {
                chips_.push_back(splitParameter(written.substr(from, to - from)));
            }
            from = to + 1;
        }
    }

    void ClassDiagramCanvas::paintChips(BLContext& ctx) const
    {
        const Row* row = chipsFor_.empty() ? nullptr : rowAt(selectedId_, selectedBand_, selectedRow_);
        if (row == nullptr || row->node.symbolId != chipsFor_) {
            return;
        }
        BLFont* mono = monoFont_.blFont();
        BLFont* ui = uiFont_.blFont();
        const BLRgba32 textColor = role(UIColorRole::ControlText);
        const BLRgba32 muted = role(UIColorRole::DisabledText);
        const BLRgba32 border = role(UIColorRole::ControlBorder);
        const double top = row->bounds.bottom() + 1.0;
        const double h = kChipsHeight - 2.0;
        const double left = row->bounds.left() + 26.0;
        // Laid out first, to size the strip.
        struct Part
        {
            double x;
            double w;
            std::string text;
            Spot::Kind kind;
            std::size_t index;
            bool spot;
        };
        std::vector<Part> parts;
        double x = left + 6.0;
        const auto put = [&](const std::string& s, BLFont* font, Spot::Kind kind, std::size_t index, bool spot, double after) {
            const double w = width(font, s);
            parts.push_back(Part{ x, w, s, kind, index, spot });
            x += w + after;
        };
        put("(", ui, Spot::Kind::Type, 0, false, 4.0);
        for (std::size_t i = 0; i < chips_.size(); ++i) {
            const Parameter& p = chips_[i];
            put(p.type, mono, Spot::Kind::ChipType, i, true, 5.0);
            if (!p.name.empty()) {
                put(p.name, mono, Spot::Kind::ChipName, i, true, 4.0);
            }
            if (!p.defaultValue.empty()) {
                put("= " + p.defaultValue, mono, Spot::Kind::Type, i, false, 4.0);
            }
            put("x", ui, Spot::Kind::ChipRemove, i, true, 10.0);
        }
        put("+", ui, Spot::Kind::ChipAdd, 0, true, 4.0);
        put(")", ui, Spot::Kind::Type, 0, false, 0.0);
        const double right = x + 6.0;
        ctx.set_fill_style(role(UIColorRole::ControlBackground));
        ctx.fill_round_rect(BLRoundRect(left, top, right - left, h, 4.0, 4.0));
        ctx.set_stroke_style(role(UIColorRole::LinkText));
        ctx.set_stroke_width(1.0);
        ctx.stroke_round_rect(BLRoundRect(left, top, right - left, h, 4.0, 4.0));
        for (const Part& part : parts) {
            BLFont* font = part.kind == Spot::Kind::ChipType || part.kind == Spot::Kind::ChipName || part.text.rfind("= ", 0) == 0 ? mono : ui;
            BLRgba32 color = part.kind == Spot::Kind::ChipRemove || part.kind == Spot::Kind::ChipAdd || !part.spot ? muted : textColor;
            if (part.kind == Spot::Kind::ChipType) {
                const classmodel::Type* type = model_->snapshot().find(selectedId_);
                std::vector<std::string> params = type != nullptr ? type->templateParams : std::vector<std::string>();
                if (type != nullptr) {
                    for (const classmodel::Method& m : type->methods) {
                        if (m.id == chipsFor_) {
                            params.insert(params.end(), m.templateParams.begin(), m.templateParams.end());
                        }
                    }
                }
                color = usesTemplateParameter(part.text, params) ? toneColor(ExplorerNode::Tone::Template) : textColor;
                // A dotted underline: click to change it.
                ctx.set_stroke_style(border);
                strokeLine(ctx, newui::Point(static_cast<float>(part.x), static_cast<float>(top + h - 4.0)),
                           newui::Point(static_cast<float>(part.x + part.w), static_cast<float>(top + h - 4.0)), true);
            }
            text(ctx, font, part.x, baselineIn(font, top, h), part.text, color);
            if (part.spot) {
                addSpot(part.kind, newui::Rect(static_cast<float>(part.x - 2.0), static_cast<float>(top), static_cast<float>(part.w + 4.0),
                                               static_cast<float>(h)),
                        selectedId_, chipsFor_, part.kind == Spot::Kind::ChipType ? chips_[part.index].type
                                              : part.kind == Spot::Kind::ChipName ? chips_[part.index].name
                                                                                  : std::string(),
                        part.index);
            }
        }
    }

    // --- automation ---------------------------------------------------------------------------------------------------

    void ClassDiagramCanvas::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        for (const Box& box : model_->boxes()) {
            newui::AutomationItem item;
            item.kind = "box";
            item.text = box.name;
            item.detail = box.state == State::Outside ? "outside the project"
                        : box.state == State::Missing ? "not found"
                        : box.templateArguments + (box.templateArguments.empty() || box.stereotype.empty() ? "" : " ") + box.stereotype;
            item.selected = box.id == selectedId_ && selectedBand_ == npos;
            item.muted = box.state != State::Class;
            item.bounds = toLocal(box.bounds);
            out.push_back(item);
            for (std::size_t b = 0; b < box.bands.size(); ++b) {
                const Band& band = box.bands[b];
                newui::AutomationItem bandItem;
                bandItem.kind = "band";
                bandItem.text = accessLabel(band.access);
                bandItem.detail = std::to_string(band.count);
                bandItem.parent = box.name;
                bandItem.folded = band.folded;
                bandItem.bounds = toLocal(band.header);
                out.push_back(bandItem);
                if (band.folded) {
                    continue;
                }
                for (std::size_t r = 0; r < band.rows.size(); ++r) {
                    const Row& row = band.rows[r];
                    newui::AutomationItem rowItem;
                    rowItem.kind = "row";
                    rowItem.text = row.node.text;
                    rowItem.detail = row.node.detail;
                    for (const std::string& cell : row.node.cells) {
                        rowItem.detail += "   " + cell;
                    }
                    rowItem.parent = box.name;
                    rowItem.selected = box.id == selectedId_ && selectedBand_ == b && selectedRow_ == r;
                    rowItem.bounds = toLocal(row.bounds);
                    out.push_back(rowItem);
                }
            }
        }
        const std::vector<Edge>& edges = model_->edges();
        for (std::size_t i = 0; i < edges.size(); ++i) {
            const Edge& edge = edges[i];
            const Box* from = model_->box(edge.from);
            const Box* to = model_->box(edge.to);
            if (from == nullptr || to == nullptr) {
                continue;
            }
            newui::AutomationItem item;
            item.kind = "edge";
            item.text = from->name + " -> " + to->name;
            item.detail = styleWord(edge.style) + (edge.badge.empty() ? std::string() : " | " + edge.badge) +
                          (edge.member.empty() ? std::string() : " | " + edge.member);
            const newui::Rect label = edgeLabel(i);
            item.bounds = label.width() > 0.0f ? toLocal(label) : toLocal(newui::Rect(centerOf(to->bounds).x, to->bounds.top(), 1.0f, 1.0f));
            out.push_back(item);
        }
        // CL-3d: the clickable parts (the <> buttons, parameters, types, chips) and a box being added.
        for (const Spot& s : spots_) {
            newui::AutomationItem item;
            item.kind = "spot";
            item.text = spotWord(s.kind);
            item.detail = s.text;
            const Box* owner = model_->box(s.box);
            item.parent = owner != nullptr ? owner->name : std::string();
            item.bounds = toLocal(s.rect);
            out.push_back(item);
        }
        {
            newui::AutomationItem item;
            item.kind = "button";
            item.text = "add class";
            item.bounds = addButton();
            out.push_back(item);
        }
        if (draft_.active) {
            newui::AutomationItem item;
            item.kind = "draft";
            item.text = draft_.scope;
            item.bounds = toLocal(draftBounds());
            out.push_back(item);
        }
    }
}
