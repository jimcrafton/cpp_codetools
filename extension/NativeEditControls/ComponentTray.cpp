#include "ComponentTray.h"

#include "PaintUtils.h"
#include "ToolboxRegistry.h"

#include "TextEncoding.h"

#include <newui/componentproxy.h>
#include <newui/controllers.h>
#include <newui/controls.h>
#include <newui/rootview.h>
#include <newui/fontmanager.h>
#include <newui/models.h>
#include <newui/reflection.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <algorithm>

namespace CodeToolsVsix
{
    ComponentTray::ComponentTray()
    {
        setName("workspaceComponentTray");
        setVisible(true);
        onMouseDown.add(this, &ComponentTray::handleMouseDown);
        onMouseDblClick.add(this, &ComponentTray::handleMouseDblClick);
    }

    void ComponentTray::beginRename(newui::Component* component)
    {
        if (renaming_ != nullptr) {
            commitRename();
        }
        auto it = std::find(shown_.begin(), shown_.end(), component);
        if (it == shown_.end()) {
            return;
        }
        if (renameField_ == nullptr) {
            renameField_ = new newui::TextField();
            renameField_->setName("componentTrayRenameField");
            renameField_->onReturnPressed.add(this, &ComponentTray::handleRenameReturn);
            renameField_->onKeyDown.add(this, &ComponentTray::handleRenameKeyDown);
            renameField_->onLostFocus.add(this, &ComponentTray::handleRenameLostFocus);
            addChild(renameField_);
        }
        renaming_ = component;
        const newui::Rect chip = chipRect(static_cast<std::size_t>(it - shown_.begin()));
        const float left = chip.left() + kChipPadding + kIconSize + kIconGap;
        const float width = chip.right() - kChipPadding - left;
        renameField_->setBounds(newui::Rect(left, chip.top() + 1.0f, width > 60.0f ? width : 60.0f, chip.size().height - 2.0f));
        renameField_->setText(newui::utf8ToUtf16(component->name()));
        renameField_->setVisible(true);
        renameField_->controller().selectAll();
        if (newui::RootView* root = rootView()) {
            root->setFocusedSubView(renameField_);
        }
        redraw();
    }

    void ComponentTray::commitRename()
    {
        if (renaming_ == nullptr) {
            return;
        }
        newui::Component* component = renaming_;
        const std::string name = newui::utf16ToUtf8(renameField_->text());
        renaming_ = nullptr;   // before anything below can re-enter through lost focus
        endRenameField();
        if (name != component->name()) {
            onRenameRequested(*this, component, name);
        }
    }

    void ComponentTray::cancelRename()
    {
        if (renaming_ == nullptr) {
            return;
        }
        renaming_ = nullptr;
        endRenameField();
    }

    void ComponentTray::endRenameField()
    {
        renameField_->setVisible(false);
        newui::RootView* root = rootView();
        if (root != nullptr && root->focusedSubView() == renameField_) {
            root->setFocusedSubView(nullptr);
        }
        redraw();
    }

    newui::SyncReturn ComponentTray::handleRenameReturn(newui::TextField& /*sender*/)
    {
        commitRename();
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn ComponentTray::handleRenameLostFocus(newui::View& /*sender*/)
    {
        commitRename();
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn ComponentTray::handleRenameKeyDown(newui::View& /*sender*/, std::uint32_t /*keyMask*/,
        int /*keyCharVal*/, int /*repeatCount*/, std::uint32_t VKeyCode)
    {
        if (VKeyCode == static_cast<std::uint32_t>(newui::vkEscape)) {
            cancelRename();
            return newui::SyncReturn::Handled;
        }
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn ComponentTray::handleMouseDblClick(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        if (newui::Component* component = componentAt(pt)) {
            beginRename(component);
        }
        return newui::SyncReturn::Handled;
    }

    bool ComponentTray::isTrayComponent(const newui::Component& component)
    {
        if (component.isInternal()) {
            return false;
        }
        return dynamic_cast<const newui::Controller*>(&component) != nullptr
            || dynamic_cast<const newui::Model*>(&component) != nullptr
            || dynamic_cast<const newui::ComponentProxy*>(&component) != nullptr;   // the application's own class
    }

    void ComponentTray::setRoot(newui::Component* root)
    {
        rootFreeing_.disconnect();
        root_ = root;
        if (root_ != nullptr) {
            rootFreeing_ = root_->onFreeing().add([this](newui::Component&) {
                root_ = nullptr;
                refresh();
                return newui::SyncReturn::Handled;
            });
        }
        refresh();
    }

    std::vector<newui::Component*> ComponentTray::trayComponentsOf(const newui::Component& root)
    {
        std::vector<newui::Component*> found;
        for (newui::Component* component : root.components()) {
            if (isTrayComponent(*component)) {
                found.push_back(component);
            }
        }
        return found;
    }

    void ComponentTray::refresh()
    {
        shownFreeing_.clear();
        shown_.clear();
        if (root_ != nullptr) {
            for (newui::Component* component : trayComponentsOf(*root_)) {
                shown_.push_back(component);
                shownFreeing_.emplace_back(component->onFreeing().add([this](newui::Component& freeing) {
                    forget(&freeing);
                    return newui::SyncReturn::Handled;
                }));
            }
        }
        if (std::find(shown_.begin(), shown_.end(), selected_) == shown_.end()) {
            selected_ = nullptr;
        }
        if (renaming_ != nullptr && std::find(shown_.begin(), shown_.end(), renaming_) == shown_.end()) {
            cancelRename();
        }
        redraw();
    }

    void ComponentTray::forget(newui::Component* component)
    {
        auto it = std::find(shown_.begin(), shown_.end(), component);
        if (it == shown_.end()) {
            return;
        }
        // Its own connection is running this; it is dropped with the next refresh().
        shown_.erase(it);
        if (renaming_ == component) {
            cancelRename();
        }
        if (selected_ == component) {
            selected_ = nullptr;
        }
        redraw();
    }

    void ComponentTray::setSelected(newui::Component* component)
    {
        if (std::find(shown_.begin(), shown_.end(), component) == shown_.end()) {
            component = nullptr;
        }
        if (selected_ != component) {
            selected_ = component;
            redraw();
        }
    }

    std::string ComponentTray::chipLabel(const newui::Component& component) const
    {
        if (!component.name().empty()) {
            return component.name();
        }
        const std::string className = newui::ComponentProxy::classNameOf(component);
        return className.empty() ? std::string("component") : className;
    }

    float ComponentTray::chipWidth(const newui::Component& component) const
    {
        newui::Font systemFont = newui::FontManager::getSystemFont(newui::SystemUIFont::Message);
        float textWidth = 0.0f;
        if (BLFont* font = systemFont.blFont(); font != nullptr && font->is_valid()) {
            textWidth = static_cast<float>(measureTextWidth(*font, chipLabel(component)));
        }
        float width = kChipPadding + kIconSize + kIconGap + textWidth + kChipPadding;
        return width > kMaxChipWidth ? kMaxChipWidth : width;
    }

    newui::Rect ComponentTray::chipRect(std::size_t index) const
    {
        float x = kChipGap;
        for (std::size_t i = 0; i < index && i < shown_.size(); ++i) {
            x += chipWidth(*shown_[i]) + kChipGap;
        }
        float width = index < shown_.size() ? chipWidth(*shown_[index]) : 0.0f;
        return newui::Rect(x, (bounds().size().height - kChipHeight) * 0.5f, width, kChipHeight);
    }

    newui::Component* ComponentTray::componentAt(const newui::Point& pt) const
    {
        for (std::size_t i = 0; i < shown_.size(); ++i) {
            if (chipRect(i).contains(pt)) {
                return shown_[i];
            }
        }
        return nullptr;
    }

    newui::SyncReturn ComponentTray::handleMouseDown(newui::View& /*sender*/, const newui::Point& pt,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        onComponentClicked(*this, componentAt(pt));
        return newui::SyncReturn::Handled;
    }

    void ComponentTray::paint(BLContext& ctx)
    {
        const newui::Size size = bounds().size();
        ctx.set_fill_style(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBackground).toBLRgba32());
        ctx.fill_rect(BLRect(0, 0, size.width, size.height));
        ctx.set_stroke_style(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBorder).toBLRgba32());
        ctx.set_stroke_width(1.0);
        ctx.stroke_line(BLPoint(0, 0.5), BLPoint(size.width, 0.5));

        const newui::Color text = newui::UIColorManager::colorFor(newui::UIColorRole::ControlText);
        if (shown_.empty()) {
            paintText(ctx, newui::Rect(kChipGap + 4.0f, 0.0f, size.width, size.height),
                "Controllers and models you add from the Toolbox appear here",
                newui::UIColorManager::colorFor(newui::UIColorRole::MutedText));
            return;
        }

        for (std::size_t i = 0; i < shown_.size(); ++i) {
            const newui::Rect chip = chipRect(i);
            const bool selected = shown_[i] == selected_;
            const BLRoundRect shape(chip.left(), chip.top(), chip.size().width, chip.size().height, kCornerRadius);
            if (selected) {
                ctx.set_fill_style(newui::UIColorManager::colorFor(newui::UIColorRole::HighlightBackground).toBLRgba32());
                ctx.fill_round_rect(shape);
            }
            ctx.set_stroke_style(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBorder).toBLRgba32());
            ctx.stroke_round_rect(shape);

            const newui::Color ink = selected ? newui::UIColorManager::colorFor(newui::UIColorRole::HighlightText) : text;
            const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(*shown_[i]));
            // The application's own class (a stand-in here) is drawn as a controller.
            const bool appClass = dynamic_cast<const newui::ComponentProxy*>(shown_[i]) != nullptr;
            const std::string& icon = ToolboxRegistry::iconResourceNameFor(
                appClass ? std::string("ListController") : (clazz != nullptr ? clazz->name() : std::string()));
            const float iconLeft = chip.left() + kChipPadding;
            if (!icon.empty()) {
                if (const BLImage* image = tintedIcon(icon, static_cast<int>(kIconSize), ink.toBLRgba32())) {
                    ctx.blit_image(BLPoint(iconLeft, chip.top() + (kChipHeight - kIconSize) * 0.5f), *image);
                }
            }
            const float textLeft = iconLeft + kIconSize + kIconGap;
            paintText(ctx, newui::Rect(textLeft, chip.top(), chip.right() - kChipPadding - textLeft, kChipHeight),
                chipLabel(*shown_[i]), ink);
        }
    }
}
