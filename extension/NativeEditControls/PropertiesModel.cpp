#include "PropertiesModel.h"

#include <algorithm>
#include <cctype>
#include "LayoutEditingPolicy.h"

namespace CodeToolsVsix
{
    using newui::reflection::Class;
    using newui::reflection::classinfo;
    using newui::reflection::Delegate;
    using newui::reflection::Property;

    namespace
    {
        // The properties the grid lists for cls - allProperties() minus collections that nothing
        // can edit (childViews: the tree it holds is edited on the canvas and in the Outline). It
        // stays a real, serialized property; this only hides it from the grid. A collection with a
        // registered editor (a GridLayout's rows / columns) is listed like any other property.
        void gridProperties(const Class* cls, std::vector<const Property*>& out)
        {
            std::vector<const Property*> all;
            cls->allProperties(all);
            for (const Property* property : all) {
                if (!property->isCollection() || PropertyEditorRegistry::instance().hasTypeEditor(property->type())) {
                    out.push_back(property);
                }
            }
        }

        // Gates PropertiesModel::Node::readOnly for "bounds" specifically - the only Rect-typed
        // registered property (see RectPropertyEditor's own commitValue() override comment,
        // PropertyEditor.h), so ownerInstance here is always a real View* at runtime once
        // property->name() == "bounds" is confirmed. Only ever called from childOf()'s Root case
        // (below), never from the generic classifyProperty() a nested PropertyGroup also uses -
        // that keeps this safe without needing its own type check: a nested class's own instance
        // address (e.g. a ViewStyle) is never what's passed in here, only the selected View
        // itself. Mirrors DesignerView's own Move-drag arming check exactly (consult
        // policyFor(parent's real Layout), not a name/type guess) - FreePosition means bounds is
        // genuinely free to edit; anything else means the parent Layout itself computes some or
        // all of it, so a direct edit here would be silently lost (LinearReorder/GridCell) or
        // reverted (a stale AnchorLayoutParams case aside, which RectPropertyEditor's own commit
        // override handles separately) on the very next relayout.
        bool boundsReadOnlyReason(void* ownerInstance, const Property* property, std::string& reason)
        {
            if (property == nullptr || property->name() != "bounds") {
                return false;
            }
            auto* view = static_cast<newui::View*>(ownerInstance);
            newui::View* parent = view != nullptr ? view->parent() : nullptr;
            if (parent == nullptr) {
                return false;
            }
            if (policyFor(parent, view).kind() == GeometryEditKind::FreePosition) {
                return false;
            }
            const Class* layoutClass = parent->layout() != nullptr ? classinfo(typeid(*parent->layout())) : nullptr;
            reason = "Controlled by " + (layoutClass != nullptr ? layoutClass->name() : std::string("the parent's layout"));
            return true;
        }
    }

    namespace
    {
        std::string lowerCopy(const std::string& text)
        {
            std::string result = text;
            for (char& c : result) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return result;
        }

        std::string trimmed(const std::string& text)
        {
            std::size_t first = text.find_first_not_of(" \t");
            if (first == std::string::npos) {
                return std::string();
            }
            std::size_t last = text.find_last_not_of(" \t");
            return text.substr(first, last - first + 1);
        }
    }

    void PropertiesModel::setFilter(const std::string& text)
    {
        std::string clean = trimmed(text);
        if (clean == filter_) {
            return;
        }
        filter_ = clean;
        filterLower_ = lowerCopy(clean);
        onChanged(*this);
    }

    void PropertiesModel::setAlphabetical(bool alphabetical)
    {
        if (alphabetical == alphabetical_) {
            return;
        }
        alphabetical_ = alphabetical;
        onChanged(*this);
    }

    bool PropertiesModel::matches(const std::string& name) const
    {
        return !filterLower_.empty() && lowerCopy(name).find(filterLower_) != std::string::npos;
    }

    bool PropertiesModel::propertyPasses(const Property* property, const Class* ownerClass,
        void* ownerInstance, int depth) const
    {
        if (!filterActive() || matches(property->name())) {
            return true;
        }
        if (depth > 5) {
            return false;
        }
        Node node = classifyProperty(property, ownerClass, ownerInstance);
        if (node.kind == Kind::PropertyGroup) {
            const Class* nested = property->getClass(ownerInstance);
            void* nestedInstance = nested != nullptr ? property->address(ownerInstance) : nullptr;
            if (nested == nullptr || nestedInstance == nullptr) {
                return false;
            }
            std::vector<const Property*> children;
            gridProperties(nested, children);
            for (const Property* child : children) {
                if (propertyPasses(child, nested, nestedInstance, depth + 1)) {
                    return true;
                }
            }
            return false;
        }
        if (node.kind == Kind::PropertySubGroup) {
            auto editor = PropertyEditorRegistry::instance().createEditor(property, ownerClass, ownerInstance);
            if (editor != nullptr) {
                for (const std::string& name : editor->subPropertyNames()) {
                    if (matches(name)) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    std::vector<const Property*> PropertiesModel::listedProperties(const Class* cls, void* instance,
        bool showAll, bool topLevel) const
    {
        std::vector<const Property*> all;
        gridProperties(cls, all);

        std::vector<const Property*> result;
        for (const Property* property : all) {
            if (showAll || propertyPasses(property, cls, instance, 0)) {
                result.push_back(property);
            }
        }

        if (alphabetical_) {
            std::stable_sort(result.begin(), result.end(), [](const Property* a, const Property* b) {
                return lowerCopy(a->name()) < lowerCopy(b->name());
            });
            if (topLevel) {
                // "name" then "bounds" lead the list - the two you reach for most.
                std::size_t next = 0;
                for (const char* pinned : { "name", "bounds" }) {
                    auto it = std::find_if(result.begin() + next, result.end(),
                        [pinned](const Property* p) { return p->name() == pinned; });
                    if (it != result.end()) {
                        std::rotate(result.begin() + next, it, it + 1);
                        ++next;
                    }
                }
            }
        }
        return result;
    }

    std::vector<const Delegate*> PropertiesModel::listedDelegates(const Class* cls) const
    {
        std::vector<const Delegate*> all;
        cls->allDelegates(all);
        if (!filterActive() || matches("Delegates")) {
            return all;
        }
        std::vector<const Delegate*> result;
        for (const Delegate* delegate : all) {
            if (matches(delegate->name())) {
                result.push_back(delegate);
            }
        }
        return result;
    }

    bool PropertiesModel::parentRowVisible() const
    {
        return showsParentPicker() && (!filterActive() || matches("Parent"));
    }

    bool PropertiesModel::delegatesHeaderVisible(const Class* cls) const
    {
        return !listedDelegates(cls).empty();
    }

    void PropertiesModel::setSelection(newui::Component* selected)
    {
        selected_ = selected;
        rootClass_ = selected_ != nullptr ? classinfo(typeid(*selected_)) : nullptr;
        onChanged(*this);
    }

    PropertiesModel::Node PropertiesModel::classifyProperty(const Property* property,
        const Class* ownerClass, void* ownerInstance)
    {
        Node node;
        node.property = property;
        node.ownerClass = ownerClass;
        node.ownerInstance = ownerInstance;

        auto editor = PropertyEditorRegistry::instance().createEditor(property, ownerClass, ownerInstance);

        // getClass(), not classinfo(type()) - a property whose declared
        // type is a polymorphic base with no data of its own (Layout/
        // LayoutParams) resolves to the real, concrete runtime subclass
        // instead (FlexLayout/AnchorLayoutParams/...), which is what
        // actually has properties worth expanding into. Harmless/
        // identical to classinfo(type()) for every non-polymorphic
        // property (ViewStyle, etc.) - see newui::reflection::Property::
        // getClass()'s own comment.
        const Class* nested = property->getClass(ownerInstance);
        bool isNestedGroup = nested != nullptr && property->isAddressable();

        // A Layout/ViewStyle-shaped property (LayoutPropertyEditor/ViewStylePropertyEditor,
        // PropertyEditor.h) is BOTH a registered EditStyle::Dialog editor (a "swap the concrete
        // subclass" type-swap popup) AND an addressable nested Class with real properties worth
        // expanding into (e.g. style -> font) - unlike every other Dialog editor (Color/Gradient/
        // FilePath, none of which are ever addressable nested classes), drilldown wins here: the
        // group still expands exactly as before (preserves the existing, tested "expand style to
        // edit its own current fields" UX), and PropertyItem's own group-header paint() attaches
        // the type-swap popup's "..." affordance to the header row instead of replacing the whole
        // row with a leaf - see that file's own comment.
        bool isTypeSwapGroup = editor != nullptr
            && editor->editStyle() == PropertyEditor::EditStyle::Dialog && isNestedGroup;

        if (editor != nullptr && !isTypeSwapGroup) {
            node.kind = editor->editStyle() == PropertyEditor::EditStyle::SubProperties
                ? Kind::PropertySubGroup : Kind::PropertyLeaf;
            return node;
        }

        if (isNestedGroup) {
            node.kind = Kind::PropertyGroup;
            return node;
        }

        node.kind = Kind::PropertyUnsupported;
        return node;
    }

    PropertiesModel::Node PropertiesModel::childOf(const Node& container, std::size_t index) const
    {
        Node node = childOfUnflagged(container, index);
        const bool editable = node.kind == Kind::PropertyLeaf || node.kind == Kind::PropertyGroup
            || node.kind == Kind::PropertySubGroup || node.kind == Kind::SubPropertyEntry;
        if (editable && !node.readOnly && selected_ != nullptr
            && selected_->hasDesignTimeFlag(newui::DesignTimeFlags::ReadOnly)) {
            node.readOnly = true;
            node.readOnlyReason = "Managed by its owning control";
        }
        return node;
    }

    PropertiesModel::Node PropertiesModel::childOfUnflagged(const Node& container, std::size_t index) const
    {
        switch (container.kind) {
        case Kind::Root: {
            std::size_t parentRow = parentRowVisible() ? 1 : 0;
            if (parentRow != 0 && index == 0) {
                Node node;
                node.kind = Kind::ParentPicker;
                node.ownerClass = container.ownerClass;
                node.ownerInstance = container.ownerInstance;
                return node;
            }
            std::size_t propertyIndex = index - parentRow;

            std::vector<const Property*> properties =
                listedProperties(container.ownerClass, container.ownerInstance, !filterActive(), true);
            if (propertyIndex < properties.size()) {
                Node node = classifyProperty(properties[propertyIndex], container.ownerClass, container.ownerInstance);
                node.showAllChildren = !filterActive() || matches(node.property->name());
                std::string reason;
                if (boundsReadOnlyReason(container.ownerInstance, node.property, reason)) {
                    node.readOnly = true;
                    node.readOnlyReason = reason;
                }
                return node;
            }
            if (propertyIndex == properties.size() && delegatesHeaderVisible(container.ownerClass)) {
                Node node;
                node.kind = Kind::DelegatesHeader;
                node.ownerClass = container.ownerClass;
                node.ownerInstance = container.ownerInstance;
                return node;
            }
            return Node();
        }
        case Kind::PropertyGroup: {
            if (container.property->settableComponentClass() != nullptr && pickerOwner(container) != nullptr) {
                if (index == 0) {
                    Node node;
                    node.kind = Kind::ComponentPicker;
                    node.property = container.property;
                    node.ownerClass = container.ownerClass;
                    node.ownerInstance = container.ownerInstance;
                    return node;
                }
                --index;
            }
            const Class* nested = container.property->getClass(container.ownerInstance);
            void* nestedInstance = nested != nullptr ? container.property->address(container.ownerInstance) : nullptr;
            if (nested == nullptr || nestedInstance == nullptr) {
                return Node();
            }
            std::vector<const Property*> properties =
                listedProperties(nested, nestedInstance, container.showAllChildren, false);
            if (index < properties.size()) {
                Node node = classifyProperty(properties[index], nested, nestedInstance);
                node.showAllChildren = container.showAllChildren || matches(node.property->name());
                return node;
            }
            return Node();
        }
        case Kind::PropertySubGroup: {
            auto editor = PropertyEditorRegistry::instance().createEditor(
                container.property, container.ownerClass, container.ownerInstance);
            if (editor == nullptr) {
                return Node();
            }
            std::vector<std::string> names = editor->subPropertyNames();
            if (index >= names.size()) {
                return Node();
            }
            Node node;
            node.kind = Kind::SubPropertyEntry;
            node.property = container.property;
            node.ownerClass = container.ownerClass;
            node.ownerInstance = container.ownerInstance;
            node.subPropertyIndex = index;
            node.readOnly = container.readOnly;
            node.readOnlyReason = container.readOnlyReason;
            return node;
        }
        case Kind::DelegatesHeader: {
            std::vector<const Delegate*> delegates = listedDelegates(container.ownerClass);
            if (index < delegates.size()) {
                Node node;
                node.kind = Kind::DelegateEntry;
                node.delegate = delegates[index];
                node.ownerInstance = container.ownerInstance;
                return node;
            }
            return Node();
        }
        default:
            return Node();
        }
    }

    std::size_t PropertiesModel::childCountOf(const Node& node) const
    {
        switch (node.kind) {
        case Kind::Root: {
            std::vector<const Property*> properties =
                listedProperties(node.ownerClass, node.ownerInstance, !filterActive(), true);
            std::size_t parentRow = parentRowVisible() ? 1 : 0;
            return parentRow + properties.size() + (delegatesHeaderVisible(node.ownerClass) ? 1 : 0);
        }
        case Kind::PropertyGroup: {
            const std::size_t pickerRow =
                node.property->settableComponentClass() != nullptr && pickerOwner(node) != nullptr ? 1 : 0;
            const Class* nested = node.property->getClass(node.ownerInstance);
            void* nestedInstance = nested != nullptr ? node.property->address(node.ownerInstance) : nullptr;
            if (nested == nullptr || nestedInstance == nullptr) {
                return pickerRow;
            }
            return pickerRow + listedProperties(nested, nestedInstance, node.showAllChildren, false).size();
        }
        case Kind::PropertySubGroup: {
            auto editor = PropertyEditorRegistry::instance().createEditor(
                node.property, node.ownerClass, node.ownerInstance);
            return editor != nullptr ? editor->subPropertyNames().size() : 0;
        }
        case Kind::DelegatesHeader:
            return listedDelegates(node.ownerClass).size();
        default:
            return 0;
        }
    }

    PropertiesModel::Node PropertiesModel::resolveNode(const std::vector<std::size_t>& path) const
    {
        if (rootClass_ == nullptr) {
            return Node();
        }

        Node current;
        current.kind = Kind::Root;
        current.ownerClass = rootClass_;
        // The most-derived object - what reflection's instance pointers always address.
        current.ownerInstance = dynamic_cast<void*>(selected_);
        current.showAllChildren = !filterActive();

        for (std::size_t index : path) {
            current = childOf(current, index);
            if (current.kind == Kind::Invalid) {
                return current;
            }
        }
        return current;
    }

    std::size_t PropertiesModel::childCount(const std::vector<std::size_t>& path) const
    {
        return childCountOf(resolveNode(path));
    }

    std::any PropertiesModel::value(const std::any& key)
    {
        auto path = std::any_cast<std::vector<std::size_t>>(key);
        Node node = resolveNode(path);
        switch (node.kind) {
        case Kind::PropertyLeaf:
        case Kind::PropertyGroup:
        case Kind::PropertyUnsupported:
        case Kind::PropertySubGroup:
            return node.property->name();
        case Kind::SubPropertyEntry: {
            auto editor = PropertyEditorRegistry::instance().createEditor(
                node.property, node.ownerClass, node.ownerInstance);
            std::vector<std::string> names = editor != nullptr ? editor->subPropertyNames() : std::vector<std::string>();
            return node.subPropertyIndex < names.size() ? names[node.subPropertyIndex] : std::string();
        }
        case Kind::ParentPicker:
            return std::string("Parent");
        case Kind::ComponentPicker:
            return std::string("Component");
        case Kind::DelegatesHeader:
            return std::string("Delegates");
        case Kind::DelegateEntry:
            return node.delegate->name();
        default:
            return std::string();
        }
    }

    PropertiesModel::Node PropertiesModel::nodeAt(const std::vector<std::size_t>& path) const
    {
        return resolveNode(path);
    }

    newui::Component* PropertiesModel::pickerOwner(const Node& node)
    {
        return node.ownerClass != nullptr && node.ownerInstance != nullptr
            ? node.ownerClass->asComponent(node.ownerInstance) : nullptr;
    }

    bool PropertiesModel::ownedWithin(const newui::Component& component, const newui::Component& owner)
    {
        for (const newui::Component* c = component.owner(); c != nullptr; c = c->owner()) {
            if (c == &owner) {
                return true;
            }
        }
        return false;
    }

    std::string PropertiesModel::componentPickerLabel(const Node& node)
    {
        newui::Component* owner = pickerOwner(node);
        newui::Component* current = node.property != nullptr && node.ownerInstance != nullptr
            ? node.property->componentValue(node.ownerInstance) : nullptr;
        if (current == nullptr || owner == nullptr) {
            return "(none)";
        }
        if (ownedWithin(*current, *owner)) {
            return "(own)";
        }
        return current->name().empty() ? std::string("(unnamed)") : current->name();
    }

    std::string PropertiesModel::handlerLabel(const std::string& descriptor) const
    {
        return handlerLabelOf(descriptor, delegatePresenter_.controllerName ? delegatePresenter_.controllerName() : std::string());
    }

    std::string PropertiesModel::handlerLabelOf(const std::string& descriptor, const std::string& controllerName)
    {
        const std::size_t at = descriptor.find('@');
        const std::size_t dot = at == std::string::npos ? std::string::npos : descriptor.find('.', at);
        if (at == std::string::npos || at == 0 || dot == std::string::npos || dot + 1 >= descriptor.size()) {
            return descriptor;
        }
        const std::string object = descriptor.substr(0, at);
        const std::string method = descriptor.substr(dot + 1);
        return object == "this" || (!controllerName.empty() && object == controllerName) ? method : object + "." + method;
    }

    std::string PropertiesModel::statusPhrase(cpptools::BindingStatus status)
    {
        switch (status) {
        case cpptools::BindingStatus::Ok: return std::string();
        case cpptools::BindingStatus::ControllerMissing: return "controller missing";
        case cpptools::BindingStatus::ObjectMissing: return "member missing";
        case cpptools::BindingStatus::MethodMissing: return "method missing";
        case cpptools::BindingStatus::HeaderErrors: return "header doesn't compile";
        case cpptools::BindingStatus::SignatureMismatch: return "signature changed";
        case cpptools::BindingStatus::NotWired: return "not wired";
        case cpptools::BindingStatus::CannotVerify: return "can't verify";
        }
        return std::string();
    }

    std::vector<std::string> PropertiesModel::delegateChipLabels(const Node& node) const
    {
        std::vector<std::string> labels;
        if (node.delegate == nullptr) {
            return labels;
        }
        for (const std::string& listener : node.delegate->describedListeners(node.ownerInstance)) {
            const std::string label = handlerLabel(listener);
            std::optional<cpptools::BindingCheck> check;
            if (delegatePresenter_.status) {
                check = delegatePresenter_.status(static_cast<newui::Component*>(node.ownerInstance),
                                                  node.delegate->name(), listener);
            }
            if (check && check->status != cpptools::BindingStatus::Ok) {
                const char* marker = check->status == cpptools::BindingStatus::CannotVerify ? "? " : "! ";
                labels.push_back(marker + label + " (" + statusPhrase(check->status) + ")");
            } else {
                labels.push_back(label);
            }
        }
        return labels;
    }

    std::string PropertiesModel::delegateRowText(const Node& node) const
    {
        if (node.delegate == nullptr) {
            return std::string();
        }
        const std::vector<std::string> labels = delegateChipLabels(node);
        if (labels.empty()) {
            std::string empty = delegatePresenter_.emptyText ? delegatePresenter_.emptyText() : std::string();
            return empty.empty() ? "(no listeners)" : empty;
        }

        std::string text;
        for (std::size_t i = 0; i < labels.size(); ++i) {
            text += (i > 0 ? ", " : "") + labels[i];
        }
        return text;
    }
}
