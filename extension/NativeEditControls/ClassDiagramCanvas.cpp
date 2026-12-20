#include "ClassDiagramCanvas.h"

#include "InlineEditField.h"
#include "MemberEditMenu.h"
#include "PaintUtils.h"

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

#include <windows.h>

#include <cmath>
#include <functional>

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
        target->onTextDragOver.add([this](newui::DropTarget&, const std::wstring& text, const newui::Point&, newui::DropEffect& effect) {
            const classmodel::Type* type = model_->snapshot().findByName(newui::wideToUtf8(text));
            if (type == nullptr || model_->document().find(type->id) != nullptr) {
                effect = newui::DropEffect::None;
            }
            return newui::SyncReturn::Handled;
        });
        target->onTextDroppedAt.add([this](newui::DropTarget&, const std::wstring& text, const newui::Point& at) {
            const classmodel::Type* type = model_->snapshot().findByName(newui::wideToUtf8(text));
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
        rowTooltip_.hide();
        if (newui::RootView* root = rootView()) {
            root->setFocusedSubView(this);
        }
        const Hit hit = hitTest(point);
        if ((buttons & newui::mbmRightButton) != 0) {
            if (hit.kind != Hit::Kind::None) {
                select(hit.id, hit.kind == Hit::Kind::Row ? hit.band : npos, hit.row);
            }
            newui::RunLoop::current().post(this, [this, hit]() { showContextMenu(hit); });   // after the press
            return newui::SyncReturn::Handled;
        }
        if ((buttons & newui::mbmLeftButton) == 0) {
            return newui::SyncReturn::Ignored;
        }
        dragStart_ = point;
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
        if (drag_ == Drag::Pan) {
            classmodel::DiagramView view = model_->document().view;
            view.scrollX = dragOrigin_.x - dx;
            view.scrollY = dragOrigin_.y - dy;
            model_->setView(view);
            repaint();
        } else if (dx * dx + dy * dy >= 9.0f) {
            model_->moveBox(selectedId_, std::round(dragOrigin_.x + dx / zoom()), std::round(dragOrigin_.y + dy / zoom()));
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
        rowTooltip_.show(rootView()->windowHandle(), long(screen.x), long(screen.y), newui::utf8ToWide(*problems));
    }

    newui::SyncReturn ClassDiagramCanvas::handleMouseUp(newui::View&, const newui::Point& point, std::uint32_t, std::uint32_t keys)
    {
        if (drag_ == Drag::Row) {
            drag_ = Drag::None;
            if (rowDrag_.started) {
                updateDrop(point);
                finishRowDrag((keys & newui::kmShift) != 0 || ::GetKeyState(VK_SHIFT) < 0);
            }
            endRowDrag();
            return newui::SyncReturn::Handled;
        }
        const bool dragging = drag_ != Drag::None;
        drag_ = Drag::None;
        return dragging ? newui::SyncReturn::Handled : newui::SyncReturn::Ignored;
    }

    newui::SyncReturn ClassDiagramCanvas::handleDoubleClick(newui::View&, const newui::Point& point, std::uint32_t, std::uint32_t)
    {
        const Hit hit = hitTest(point);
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
        if (vk == newui::vkLetterZ && (keys & newui::kmCtrl) != 0 && (keys & newui::kmShift) == 0) {
            onUndoWanted(*this);
            return newui::SyncReturn::Handled;
        }
        if (vk == newui::vkEscape && drag_ == Drag::Row) {
            drag_ = Drag::None;
            endRowDrag();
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
        if (inline_ == nullptr) {
            inline_ = new InlineEditField();
            addChild(inline_);
            connect(inline_->onCommitted, [this](InlineEditField&, const std::string& text) {
                MemberEditRequest request = inlineRequest_;
                request.text = text;
                requestEdit(request);
                return newui::SyncReturn::Handled;
            });
            connect(inline_->onCompletionsWanted, [this](InlineEditField&, const std::string& typed, std::vector<std::string>& out) {
                out = typeCompletions(model_->snapshot(), typed, InlineEditField::kMaxCompletions);
                return newui::SyncReturn::Handled;
            });
        }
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
        if (backend == nullptr || type == nullptr) {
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
        model_->showEmptyBands(std::string());
        repaint();
    }

    void ClassDiagramCanvas::paintDrop(BLContext& ctx) const
    {
        if (drag_ != Drag::Row || !rowDrag_.started) {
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
        paintEdges(ctx);
        for (const Box& box : model_->boxes()) {
            paintBox(ctx, box, namesOnly);
        }
        paintDrop(ctx);
        ctx.restore();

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

            // The worded badge, then the field's icon and name.
            const newui::Rect label = edgeLabel(i);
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
                                       : model_->ready() ? "not found" : "reading the project...";
                text(ctx, smallFont, r.left() + 30.0, baselineIn(smallFont, top + lineHeight, 14.0), note,
                     box.state == State::Missing && model_->ready() ? warnColor() : muted);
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
        const std::string name = fit(bold, box.name, h.width() - 40.0);
        const double nameX = h.left() + (h.width() - width(bold, name)) * 0.5;
        paintIcon(nameX - 22.0 > h.left() + 4.0 ? nameX - 22.0 : h.left() + 4.0, nameTop + nameHeight * 0.5, 16.0f, headerText);
        text(ctx, bold, nameX, baselineIn(bold, nameTop, nameHeight), name, headerText);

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
                for (std::size_t c = row.node.cells.size(); c-- > 0;) {
                    const std::string& cell = row.node.cells[c];
                    const double w = width(smallFont, cell);
                    if (right - w < x + 40.0) {
                        break;
                    }
                    right -= w;
                    const ExplorerNode::Tone tone = c < row.node.cellTones.size() ? row.node.cellTones[c] : ExplorerNode::Tone::Normal;
                    text(ctx, smallFont, right, baselineIn(smallFont, rr.top(), rr.height()), cell, rowSelected ? nameColor : toneColor(tone));
                    right -= 8.0;
                }
                const std::string rowName = fit(ui, row.node.text, right - x);
                text(ctx, ui, x, baselineIn(ui, rr.top(), rr.height()), rowName, nameColor);
                x += width(ui, rowName) + 8.0;
                if (!row.node.detail.empty() && right - x > 20.0) {
                    text(ctx, mono, x, baselineIn(mono, rr.top(), rr.height()), fit(mono, row.node.detail, right - x),
                         rowSelected ? nameColor : muted);
                }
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
                        : box.state == State::Missing ? "not found" : box.stereotype;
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
    }
}
