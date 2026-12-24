// Claude's Designer tools (docs/ide-claude-panel-plan.md, C-6): the design read as plain data, and changed through
// the same undoable steps the user's own actions push.
// json5's output header first: its inline code uses std::numeric_limits<>::max, which Windows.h's macro breaks.
#include <json5/json5.hpp>
#include <json5/json5_input.hpp>
#include <json5/json5_output.hpp>

#include "DesignerView.h"

#include "ComponentTray.h"
#include "DetachedItemKeeper.h"
#include "DesignerClipboard.h"
#include "DocumentOutline.h"
#include "LayoutEditingPolicy.h"
#include "PropertiesGrid.h"
#include "ToolboxRegistry.h"

#include <newui/componentproxy.h>
#include <newui/layout.h>
#include <newui/reflectionio.h>
#include <newui/utils.h>

#include <cctype>
#include <set>
#include <sstream>
#include <stdexcept>
#include <typeindex>

namespace CodeToolsVsix
{
    namespace
    {
        using newui::reflection::Class;
        using newui::reflection::Property;

        std::string jsonQuoted(const std::string& text)
        {
            std::string out = "\"";
            for (char c : text) {
                const auto u = static_cast<unsigned char>(c);
                if (c == '"' || c == '\\') {
                    out += '\\';
                    out += c;
                } else if (c == '\n') {
                    out += "\\n";
                } else if (c == '\r') {
                    out += "\\r";
                } else if (c == '\t') {
                    out += "\\t";
                } else if (u < 0x20) {
                    static const char* const digits = "0123456789abcdef";
                    out += "\\u00";
                    out += digits[u >> 4];
                    out += digits[u & 15];
                } else {
                    out += c;
                }
            }
            return out + "\"";
        }

        // Compact JSON for one value.
        std::string jsonOf(const json5::value& value)
        {
            std::ostringstream os;
            json5::writer_params params;
            params.compact = true;
            params.json_compatible = true;
            json5::to_stream(os, value, params, 0);
            return os.str();
        }

        std::string stringOf(const json5::value& object, const char* key)
        {
            json5::object_view view(object);
            auto it = view.find(key);
            return it != view.end() && (*it).second.is_string() ? std::string((*it).second.get_c_str("")) : std::string();
        }

        json5::value valueOf(const json5::value& object, const char* key)
        {
            json5::object_view view(object);
            auto it = view.find(key);
            return it != view.end() ? (*it).second : json5::value();
        }

        bool has(const json5::value& object, const char* key)
        {
            json5::object_view view(object);
            return view.find(key) != view.end();
        }

        const Property* findProperty(const Class& clazz, const std::string& name)
        {
            std::vector<const Property*> properties;
            clazz.allProperties(properties);
            for (const Property* property : properties) {
                if (property->name() == name) {
                    return property;
                }
            }
            return nullptr;
        }

        bool isNumberType(std::type_index type)
        {
            static const std::set<std::type_index> numbers = {
                typeid(int), typeid(unsigned int), typeid(long), typeid(unsigned long), typeid(long long),
                typeid(unsigned long long), typeid(short), typeid(unsigned short), typeid(signed char),
                typeid(unsigned char), typeid(float), typeid(double) };
            return numbers.count(type) != 0;
        }

        std::string joined(const std::vector<std::string>& items, const char* separator = ", ")
        {
            std::string out;
            for (const std::string& item : items) {
                if (!out.empty()) {
                    out += separator;
                }
                out += item;
            }
            return out;
        }

        std::vector<std::string> enumNames(const newui::reflection::Enum& valueEnum)
        {
            std::vector<std::string> names;
            for (const newui::reflection::EnumValue& value : valueEnum.values()) {
                names.push_back(value.name);
            }
            return names;
        }

        // A property's value kind, as designer_classes shows it.
        std::string typeName(const Property& property)
        {
            if (property.settableComponentClass() != nullptr) {
                return "@" + property.settableComponentClass()->name();
            }
            if (property.isCollection()) {
                return "list";
            }
            const std::type_index type = property.type();
            if (const newui::reflection::Enum* valueEnum = newui::reflection::ReflectionRegistry::getEnum(type)) {
                return valueEnum->isFlags() ? "flags " + valueEnum->name() : "enum " + valueEnum->name();
            }
            if (type == typeid(bool)) {
                return "bool";
            }
            if (isNumberType(type)) {
                return "number";
            }
            if (type == typeid(std::string) || type == typeid(std::wstring)) {
                return "string";
            }
            if (const Class* clazz = newui::reflection::classinfo(type)) {
                return clazz->name();
            }
            return "value";
        }

        bool checkValue(const Property& property, const json5::value& value, const std::string& path, std::string& error,
                        void* instance = nullptr);

        // An object value for a property of class `declared`: its "type" (when given) and every key it sets.
        bool checkObject(const Class* declared, const json5::value& value, const std::string& path, std::string& error)
        {
            const Class* clazz = declared;
            const std::string type = stringOf(value, "type");
            if (!type.empty()) {
                clazz = newui::reflection::classinfo(type);
                if (clazz == nullptr) {
                    error = path + ": there is no class \"" + type + "\"";
                    return false;
                }
                if (declared != nullptr && !clazz->isOrDerivesFrom(declared)) {
                    error = path + ": " + type + " is not a " + declared->name();
                    return false;
                }
            }
            if (clazz == nullptr) {
                return true;
            }
            for (auto [key, item] : json5::object_view(value)) {
                const std::string name = key;
                if (name == "type") {
                    continue;
                }
                const Property* nested = findProperty(*clazz, name);
                if (nested == nullptr) {
                    error = path + ": " + clazz->name() + " has no property \"" + name + "\"";
                    return false;
                }
                if (!checkValue(*nested, item, path + "." + name, error)) {
                    return false;
                }
            }
            return true;
        }

        // value is what a .newui file would hold for property: the kind its type needs, enums by their names. instance:
        // the object that has the property, when it exists (an object value without "type" is read into what it holds).
        bool checkValue(const Property& property, const json5::value& value, const std::string& path, std::string& error,
                        void* instance)
        {
            const std::type_index type = property.type();
            if (value.is_null()) {
                return true;
            }
            if (property.isCollection()) {
                if (!value.is_array()) {
                    error = path + " needs a list";
                    return false;
                }
                return true;
            }
            if (const newui::reflection::Enum* valueEnum = newui::reflection::ReflectionRegistry::getEnum(type)) {
                const std::vector<std::string> names = enumNames(*valueEnum);
                auto known = [&names](const json5::value& item) {
                    return item.is_string() && std::find(names.begin(), names.end(), std::string(item.get_c_str(""))) != names.end();
                };
                if (valueEnum->isFlags()) {
                    if (!value.is_array()) {
                        error = path + " needs a list of " + valueEnum->name() + " names: " + joined(names);
                        return false;
                    }
                    for (const json5::value& item : json5::array_view(value)) {
                        if (!known(item)) {
                            error = path + ": " + jsonOf(item) + " is not one of " + joined(names);
                            return false;
                        }
                    }
                    return true;
                }
                if (!known(value)) {
                    error = path + ": " + jsonOf(value) + " is not one of " + joined(names);
                    return false;
                }
                return true;
            }
            if (type == typeid(bool)) {
                if (!value.is_boolean()) {
                    error = path + " needs true or false, not " + jsonOf(value);
                    return false;
                }
                return true;
            }
            if (isNumberType(type)) {
                if (!value.is_number()) {
                    error = path + " needs a number, not " + jsonOf(value);
                    return false;
                }
                return true;
            }
            if (type == typeid(std::string) || type == typeid(std::wstring)) {
                if (!value.is_string()) {
                    error = path + " needs a string, not " + jsonOf(value);
                    return false;
                }
                return true;
            }
            if (const Class* clazz = newui::reflection::classinfo(type)) {
                if (value.is_string()) {
                    return true;   // a class written as text (a Color: "#ff0000" or a theme role)
                }
                if (!value.is_object()) {
                    error = path + " needs an object (" + clazz->name() + "), not " + jsonOf(value);
                    return false;
                }
                const Class* held = instance != nullptr ? property.getClass(instance) : nullptr;
                if (held != nullptr && !has(value, "type")) {
                    return checkObject(held, value, path, error);
                }
                return checkObject(clazz, value, path, error);
            }
            return true;
        }

        // The ToolboxRegistry entries: what can be added, with the class each makes.
        struct ScriptToolboxEntry
        {
            std::string category;
            const ToolboxEntry* entry = nullptr;
            std::string className;
        };

        std::vector<ScriptToolboxEntry> scriptToolbox()
        {
            std::vector<ScriptToolboxEntry> out;
            for (const ToolboxCategory& category : ToolboxRegistry::categories()) {
                for (const ToolboxEntry& entry : category.entries) {
                    newui::Component* sample = entry.isComponent() ? entry.componentFactory() : entry.factory();
                    const Class* clazz = sample != nullptr ? newui::reflection::classinfo(typeid(*sample)) : nullptr;
                    if (sample != nullptr) {
                        sample->free();
                    }
                    out.push_back({ category.displayName, &entry, clazz != nullptr ? clazz->name() : std::string() });
                }
            }
            return out;
        }

        void appendProperties(const std::string& text, std::string& out)
        {
            static const std::set<std::string> skipped = { "type", "name", "childViews", "components", "meta", "bounds" };
            json5::document doc;
            out += "{";
            bool first = true;
            if (!json5::from_string(text, doc) && doc.is_object()) {
                for (auto [key, item] : json5::object_view(doc)) {
                    if (skipped.count(key) != 0) {
                        continue;
                    }
                    out += (first ? "" : ",") + jsonQuoted(key) + ":" + jsonOf(item);
                    first = false;
                }
            }
            out += "}";
        }

        std::string boundsJson(const newui::Rect& r)
        {
            std::ostringstream os;
            os << "{\"x\":" << r.left() << ",\"y\":" << r.top() << ",\"width\":" << r.width() << ",\"height\":"
               << r.height() << "}";
            return os.str();
        }
    }

    std::vector<newui::SubView*> DesignerView::scriptChildren(newui::View& parent) const
    {
        std::vector<newui::SubView*> out;
        for (newui::SubView* child : parent.childViews()) {
            if (child->isInternal()) {
                const std::vector<newui::SubView*> inner = scriptChildren(*child);
                out.insert(out.end(), inner.begin(), inner.end());
            } else {
                out.push_back(child);
            }
        }
        return out;
    }

    std::vector<newui::Component*> DesignerView::scriptNamed(const std::string& name) const
    {
        std::vector<newui::Component*> out;
        if (workspace_ == nullptr || name.empty()) {
            return out;
        }
        std::vector<newui::SubView*> pending = scriptChildren(*workspace_->rootViewProxy());
        while (!pending.empty()) {   // in document order
            newui::SubView* view = pending.front();
            pending.erase(pending.begin());
            if (view->name() == name) {
                out.push_back(view);
            }
            const std::vector<newui::SubView*> children = scriptChildren(*view);
            pending.insert(pending.begin(), children.begin(), children.end());
        }
        for (newui::Component* component : trayComponents()) {
            if (component->name() == name) {
                out.push_back(component);
            }
        }
        return out;
    }

    std::string DesignerView::scriptAddress(const newui::Component& component) const
    {
        newui::RootViewProxy* root = workspace_ != nullptr ? workspace_->rootViewProxy() : nullptr;
        if (&component == root) {
            return "root";
        }
        if (!component.name().empty() && scriptNamed(component.name()).size() == 1) {
            return component.name();
        }
        auto* view = dynamic_cast<const newui::SubView*>(&component);
        if (view == nullptr || root == nullptr) {
            return component.name();
        }
        // The path from the top: each step a name, or "#i" for an unnamed one.
        std::vector<std::string> steps;
        const newui::View* at = view;
        while (at != nullptr && at != root) {
            const newui::View* parent = at->parent();
            while (parent != nullptr && parent != root && parent->isInternal()) {
                parent = parent->parent();
            }
            std::string step = at->name();
            if (step.empty() && parent != nullptr) {
                const std::vector<newui::SubView*> siblings = scriptChildren(*const_cast<newui::View*>(parent));
                const auto it = std::find(siblings.begin(), siblings.end(), at);
                step = "#" + std::to_string(static_cast<std::size_t>(it - siblings.begin()));
            }
            steps.insert(steps.begin(), step);
            at = parent;
        }
        return joined(steps, "/");
    }

    newui::Component* DesignerView::scriptComponent(const std::string& address, std::string& error) const
    {
        if (workspace_ == nullptr) {
            error = "no design is open";
            return nullptr;
        }
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        if (address.empty() || address == "root") {
            return root;
        }
        if (address.find('/') == std::string::npos && address[0] != '#') {
            const std::vector<newui::Component*> named = scriptNamed(address);
            if (named.empty()) {
                error = "there is no component named \"" + address + "\"";
                return nullptr;
            }
            if (named.size() > 1) {
                std::vector<std::string> paths;
                for (newui::Component* component : named) {
                    paths.push_back(scriptAddress(*component));
                }
                error = "\"" + address + "\" names " + std::to_string(named.size()) + " components: use a path (" +
                    joined(paths) + ")";
                return nullptr;
            }
            return named.front();
        }
        newui::View* at = root;
        std::size_t start = 0;
        while (start <= address.size()) {
            std::size_t end = address.find('/', start);
            if (end == std::string::npos) {
                end = address.size();
            }
            const std::string step = address.substr(start, end - start);
            const std::vector<newui::SubView*> children = scriptChildren(*at);
            newui::SubView* next = nullptr;
            if (!step.empty() && step[0] == '#') {
                const std::string digits = step.substr(1);
                if (!digits.empty() && std::all_of(digits.begin(), digits.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) {
                    const std::size_t index = static_cast<std::size_t>(std::stoul(digits));
                    next = index < children.size() ? children[index] : nullptr;
                }
            } else {
                for (newui::SubView* child : children) {
                    if (child->name() == step) {
                        next = child;
                        break;
                    }
                }
            }
            if (next == nullptr) {
                error = "\"" + address + "\": nothing called \"" + step + "\" under " +
                    (at == root ? std::string("root") : scriptAddress(*at));
                return nullptr;
            }
            at = next;
            start = end + 1;
        }
        return at;
    }

    void DesignerView::scriptEntry(newui::Component& component, bool allProperties, std::string& out) const
    {
        const std::string className = newui::ComponentProxy::classNameOf(component);
        out += "{\"name\":" + jsonQuoted(scriptAddress(component));
        out += ",\"class\":" + jsonQuoted(className.empty() ? std::string("?") : className);
        const std::vector<newui::Component*> tray = trayComponents();
        if (auto* view = dynamic_cast<newui::SubView*>(&component)) {
            newui::View* parent = view->parent();
            while (parent != nullptr && parent != workspace_->rootViewProxy() && parent->isInternal()) {
                parent = parent->parent();
            }
            if (view != workspace_->rootViewProxy()) {
                out += ",\"parent\":" + jsonQuoted(parent != nullptr ? scriptAddress(*parent) : std::string("root"));
            }
            out += ",\"bounds\":" + boundsJson(view->bounds());
            out += ",\"properties\":";
            appendProperties(DesignerClipboard::serialize(*view, tray, allProperties), out);
        } else {
            out += ",\"properties\":";
            appendProperties(DesignerClipboard::serializeComponent(component, tray, allProperties), out);
        }
        out += "}";
    }

    bool DesignerView::scriptState(const ScriptOptions& options, std::string& json, std::string& error)
    {
        if (workspace_ == nullptr || document_ == nullptr) {
            error = "no design is open";
            return false;
        }
        newui::RootViewProxy* root = workspace_->rootViewProxy();
        newui::Component* top = scriptComponent(options.component, error);
        if (top == nullptr) {
            return false;
        }
        std::string out = "{\"document\":" + jsonQuoted(shape_ == DocumentShape::Fragment ? "Fragment" : "Frame");
        out += ",\"controller\":";
        const std::optional<ControllerRef> controller = controllerRef();
        out += controller ? std::string("{\"className\":") + jsonQuoted(controller->className) + ",\"name\":" +
            jsonQuoted(controller->name) + ",\"header\":" + jsonQuoted(controller->header) + "}" : std::string("null");
        out += ",\"addressing\":\"a component is named by its name, or by a path of names from the top "
               "(panel/saveButton) when the name is used more than once; #i is the i-th unnamed child; root is the "
               "design root\"";

        std::vector<std::string> entries;
        std::size_t omitted = 0;
        std::size_t used = out.size();
        auto addEntry = [&](newui::Component& component) {
            if (used > options.maxChars) {
                ++omitted;
                return;
            }
            std::string entry;
            scriptEntry(component, options.allProperties, entry);
            used += entry.size();
            entries.push_back(std::move(entry));
        };
        if (auto* topView = dynamic_cast<newui::SubView*>(top)) {
            std::vector<newui::SubView*> pending = { topView };
            while (!pending.empty()) {
                newui::SubView* view = pending.front();
                pending.erase(pending.begin());
                addEntry(*view);
                const std::vector<newui::SubView*> children = scriptChildren(*view);
                pending.insert(pending.begin(), children.begin(), children.end());
            }
        } else {
            addEntry(*top);
        }
        out += ",\"components\":[" + joined(entries, ",") + "]";

        entries.clear();
        if (top == root) {
            for (newui::Component* component : trayComponents()) {
                addEntry(*component);
            }
        }
        out += ",\"tray\":[" + joined(entries, ",") + "]";

        std::vector<std::string> selection;
        for (newui::SubView* view : viewDesignerController_->selected()) {
            selection.push_back(jsonQuoted(scriptAddress(*view)));
        }
        if (newui::Component* chip = selectedComponent()) {
            selection.push_back(jsonQuoted(scriptAddress(*chip)));
        }
        out += ",\"selection\":[" + joined(selection, ",") + "]";
        if (omitted != 0) {
            out += ",\"cut\":" + jsonQuoted(std::to_string(omitted) + " more components left out: ask for one with "
                                        "\"component\" to see its subtree");
        }
        out += "}";
        json = std::move(out);
        return true;
    }

    bool DesignerView::scriptClasses(const std::string& className, std::string& json, std::string& error)
    {
        const std::vector<ScriptToolboxEntry> toolbox = scriptToolbox();
        if (className.empty()) {
            std::string out = "{\"toolbox\":[";
            std::string category;
            bool firstEntry = true;
            for (const ScriptToolboxEntry& entry : toolbox) {
                if (entry.category != category) {
                    out += category.empty() ? std::string() : std::string("]},");
                    out += "{\"category\":" + jsonQuoted(entry.category) + ",\"entries\":[";
                    category = entry.category;
                    firstEntry = true;
                }
                out += (firstEntry ? "" : ",") + std::string("{\"entry\":") + jsonQuoted(entry.entry->displayName) +
                    ",\"class\":" + jsonQuoted(entry.className) + (entry.entry->isComponent() ? ",\"tray\":true" : "") + "}";
                firstEntry = false;
            }
            out += category.empty() ? "]" : "]}]";
            out += ",\"layouts\":{\"note\":" + jsonQuoted(
                "a container's layout property places its children; each child's layoutParams says how. AnchorLayout "
                "(the root's): anchors pin edges with margins, a child keeps its bounds. FlexLayout: a row or column. "
                "GridLayout: rows and columns, each child in a cell. Ask designer_classes for a class to see its "
                "properties.") + ",\"classes\":[";
            bool first = true;
            for (const char* name : { "AnchorLayout", "AnchorLayoutParams", "FlexLayout", "FlexLayoutParams", "GridLayout",
                                      "GridLayoutParams", "CardLayout" }) {
                if (newui::reflection::classinfo(std::string(name)) != nullptr) {
                    out += (first ? "" : ",") + jsonQuoted(name);
                    first = false;
                }
            }
            out += "]}}";
            json = std::move(out);
            return true;
        }

        // A toolbox entry's name stands for the class it makes.
        std::string name = className;
        for (const ScriptToolboxEntry& entry : toolbox) {
            if (entry.entry->displayName == className && !entry.className.empty()) {
                name = entry.className;
            }
        }
        const Class* clazz = newui::reflection::classinfo(name);
        if (clazz == nullptr) {
            error = "there is no class \"" + className + "\"";
            return false;
        }
        // Defaults come from a fresh object of the class, written with every property.
        json5::document defaults;
        {
            void* raw = nullptr;
            clazz->createInstance(&raw);
            if (newui::Component* sample = raw != nullptr ? clazz->asComponent(raw) : nullptr) {
                newui::reflection::ObjectWriter writer;
                writer.setWriteDefaults(true);
                writer.plan(clazz, raw);
                clazz->write(raw, &writer, std::string());
                defaults = writer.doc;
                sample->free();
            }
        }
        std::string out = "{\"class\":" + jsonQuoted(clazz->name());
        out += ",\"properties\":[";
        std::vector<const Property*> properties;
        clazz->allProperties(properties);
        bool first = true;
        for (const Property* property : properties) {
            if (property->name() == "childViews" || property->name() == "components") {
                continue;
            }
            out += (first ? "" : ",") + std::string("{\"name\":") + jsonQuoted(property->name()) + ",\"type\":" +
                jsonQuoted(typeName(*property));
            if (const newui::reflection::Enum* valueEnum = newui::reflection::ReflectionRegistry::getEnum(property->type())) {
                std::vector<std::string> names;
                for (const std::string& value : enumNames(*valueEnum)) {
                    names.push_back(jsonQuoted(value));
                }
                out += ",\"values\":[" + joined(names, ",") + "]";
            }
            if (defaults.is_object() && has(defaults, property->name().c_str())) {
                out += ",\"default\":" + jsonOf(valueOf(defaults, property->name().c_str()));
            }
            out += "}";
            first = false;
        }
        out += "],\"delegates\":[";
        std::vector<const newui::reflection::Delegate*> delegates;
        clazz->allDelegates(delegates);
        first = true;
        for (const newui::reflection::Delegate* d : delegates) {
            out += (first ? "" : ",") + jsonQuoted(d->name());
            first = false;
        }
        out += "]}";
        json = std::move(out);
        return true;
    }

    bool DesignerView::scriptViews(const json5::value& addresses, std::vector<newui::SubView*>& views,
                                   std::vector<newui::Component*>& others, std::string& error) const
    {
        if (!addresses.is_array()) {
            error = "components must be a list of names";
            return false;
        }
        for (const json5::value& item : json5::array_view(addresses)) {
            if (!item.is_string()) {
                error = "components must be a list of names";
                return false;
            }
            newui::Component* component = scriptComponent(item.get_c_str(""), error);
            if (component == nullptr) {
                return false;
            }
            if (component == workspace_->rootViewProxy()) {
                error = "the root can't be used here";
                return false;
            }
            if (auto* view = dynamic_cast<newui::SubView*>(component)) {
                views.push_back(view);
            } else {
                others.push_back(component);
            }
        }
        return true;
    }

    void DesignerView::applyScriptProperty(newui::Component& component, const std::string& name, const std::string& json)
    {
        const Class* clazz = newui::reflection::classinfo(typeid(component));
        newui::reflection::ObjectReader reader;
        if (clazz == nullptr || json5::from_string("{" + jsonQuoted(name) + ":" + json + "}", reader.doc)) {
            throw std::runtime_error("DesignerView::applyScriptProperty: a value that was checked doesn't read");
        }
        reader.setDesignMode(true);
        for (newui::Component* shared : trayComponents()) {
            reader.addKnownComponent(shared->name(), shared);
        }
        reader.readExisting(clazz, dynamic_cast<void*>(&component));
        if (auto* view = dynamic_cast<newui::SubView*>(&component)) {
            if (name == "layout") {
                syncChildLayoutParams(*view);
            }
            view->style().markDirty();
            if (newui::View* parent = view->parent()) {
                parent->updateLayout();
            }
            view->updateLayout();
        }
        viewDesignerModel_->refresh();
        if (workspace_->propertiesPane()->selected() == &component) {
            workspace_->propertiesPane()->setSelection(&component);
        }
        refreshSourceIfUnedited();
        markDirty();
        rootView()->markDirty();
    }

    bool DesignerView::scriptSetProperty(newui::Component& component, const std::string& name, const json5::value& value,
                                         std::string& error)
    {
        const Class* clazz = newui::reflection::classinfo(typeid(component));
        if (clazz == nullptr) {
            error = "its class isn't registered";
            return false;
        }
        if (name == "name") {
            const std::string to = value.is_string() ? value.get_c_str("") : std::string();
            const bool identifier = !to.empty() && !std::isdigit(static_cast<unsigned char>(to[0])) &&
                std::all_of(to.begin(), to.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
            if (!identifier) {
                error = "name: " + jsonOf(value) + " isn't a valid C++ name";
                return false;
            }
            const std::vector<newui::Component*> named = scriptNamed(to);
            if (!named.empty() && (named.size() > 1 || named.front() != &component)) {
                error = "name: \"" + to + "\" is already used in this document";
                return false;
            }
            if (!renameComponent(&component, to)) {
                error = "name: \"" + to + "\" can't be used";
                return false;
            }
            return true;
        }
        if (name == "type" || name == "childViews" || name == "components") {
            error = name + " can't be set: add, move and delete change the tree";
            return false;
        }
        const Property* property = findProperty(*clazz, name);
        if (property == nullptr) {
            error = clazz->name() + " has no property \"" + name + "\" (designer_classes lists them)";
            return false;
        }
        if (const Class* wanted = property->settableComponentClass()) {
            newui::Component* target = nullptr;
            if (!value.is_null()) {
                std::string ref = value.is_string() ? value.get_c_str("") : std::string();
                if (!ref.empty() && ref[0] == '@') {
                    ref.erase(0, 1);
                }
                if (ref.empty()) {
                    error = name + " needs a component's name (\"@name\") or null";
                    return false;
                }
                target = scriptComponent(ref, error);
                if (target == nullptr) {
                    error = name + ": " + error;
                    return false;
                }
                const Class* targetClass = newui::reflection::classinfo(typeid(*target));
                if (targetClass == nullptr || !targetClass->isOrDerivesFrom(wanted)) {
                    error = name + " needs a " + wanted->name() + ", and " + ref + " is a " +
                        (targetClass != nullptr ? targetClass->name() : std::string("?"));
                    return false;
                }
            }
            changeComponent(&component, property, target);
            return true;
        }
        if (!checkValue(*property, value, name, error, dynamic_cast<void*>(&component))) {
            return false;
        }

        // Undo writes back what the property held, as the .newui writer gives it.
        std::string oldJson = "null";
        {
            json5::document current;
            auto* view = dynamic_cast<newui::SubView*>(&component);
            const std::string text = view != nullptr ? DesignerClipboard::serialize(*view, trayComponents(), true)
                                                     : DesignerClipboard::serializeComponent(component, trayComponents(), true);
            if (!json5::from_string(text, current) && current.is_object() && has(current, name.c_str())) {
                oldJson = jsonOf(valueOf(current, name.c_str()));
            }
        }
        // An object without "type" means the one the property holds: the reader needs its class named to read into it.
        std::string newJson = jsonOf(value);
        if (value.is_object() && !has(value, "type")) {
            if (const Class* held = property->getClass(dynamic_cast<void*>(&component))) {
                newJson = "{\"type\":" + jsonQuoted(held->name()) + (newJson == "{}" ? "" : ",") + newJson.substr(1);
            }
        }
        newui::Component* target = &component;
        newui::UndoableAction action;
        action.description = "Change " + name;
        action.doIt = [this, target, name, newJson]() { applyScriptProperty(*target, name, newJson); };
        action.undoIt = [this, target, name, oldJson]() { applyScriptProperty(*target, name, oldJson); };
        undoStack_.push(std::move(action));
        return true;
    }

    bool DesignerView::scriptAdd(const json5::value& operation, std::vector<newui::Component*>& added, std::string& error)
    {
        const std::string className = stringOf(operation, "class");
        if (className.empty()) {
            error = "class is required";
            return false;
        }
        const ToolboxEntry* chosen = nullptr;
        for (const ScriptToolboxEntry& entry : scriptToolbox()) {
            if (entry.entry->displayName == className || (chosen == nullptr && entry.className == className)) {
                chosen = entry.entry;
            }
        }
        if (chosen == nullptr) {
            error = "\"" + className + "\" is not in the Toolbox (designer_classes lists what can be added)";
            return false;
        }
        const json5::value properties = valueOf(operation, "properties");
        if (!properties.is_null() && !properties.is_object()) {
            error = "properties must be an object";
            return false;
        }

        newui::Component* made = nullptr;
        if (chosen->isComponent()) {
            made = chosen->componentFactory();
            addComponent(made);   // named, owned by the root, one undo step
        } else {
            std::string parentAddress = stringOf(operation, "parent");
            newui::Component* parentComponent = scriptComponent(parentAddress, error);
            auto* parent = dynamic_cast<newui::SubView*>(parentComponent);
            if (parent == nullptr) {
                if (parentComponent != nullptr) {
                    error = "parent \"" + parentAddress + "\" is not a view";
                }
                return false;
            }
            if (parent != workspace_->rootViewProxy() && !ToolboxRegistry::isContainer(parent)) {
                error = "parent \"" + parentAddress + "\" can't hold controls (a view holds controls once it has a layout)";
                return false;
            }
            newui::SubView* created = chosen->factory();
            created->setDesignTime(true);
            Workspace::applyNewControlGeometry(created);
            // Given layoutParams replace the new-control defaults (no stray margins, the size asked for).
            const json5::value requested = properties.is_object() ? valueOf(properties, "layoutParams") : json5::value();
            if (requested.is_object()) {
                float width = created->bounds().width();
                float height = created->bounds().height();
                if (valueOf(requested, "width").is_number()) {
                    width = static_cast<float>(valueOf(requested, "width").get<double>());
                }
                if (valueOf(requested, "height").is_number()) {
                    height = static_cast<float>(valueOf(requested, "height").get<double>());
                }
                created->setDesiredSize(newui::Size(width, height));
                created->setBounds(newui::Rect(0.0f, 0.0f, width, height));
                auto params = std::make_unique<newui::AnchorLayoutParams>(newui::Anchor::Left | newui::Anchor::Top);
                params->setWidth(width);
                params->setHeight(height);
                created->setLayoutParams(std::move(params));
            }
            const Class* clazz = newui::reflection::classinfo(typeid(*created));
            newui::UndoableAction action;
            action.description = "Add " + (clazz != nullptr ? clazz->name() : std::string("Control"));
            action.doIt = [this, created, parent]() {
                parent->addChild(created);
                syncChildLayoutParams(*parent);   // Anchor params under a Flex/Grid parent become that layout's
                parent->updateLayout();
                viewDesignerModel_->refresh();
                markDirty();
                rootView()->markDirty();
            };
            action.undoIt = [this, created, parent]() {
                parent->removeChild(created);
                parent->updateLayout();
                viewDesignerModel_->refresh();
                markDirty();
                rootView()->markDirty();
            };
            keepWhileDetached(action, { created });
            undoStack_.push(std::move(action));
            made = created;
        }
        if (made == nullptr) {
            error = "\"" + className + "\" couldn't be made";
            return false;
        }
        added.push_back(made);
        if (has(operation, "name") && !scriptSetProperty(*made, "name", valueOf(operation, "name"), error)) {
            return false;
        }
        if (properties.is_object()) {
            for (auto [key, value] : json5::object_view(properties)) {
                if (!scriptSetProperty(*made, key, value, error)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool DesignerView::scriptMove(const json5::value& operation, std::string& error)
    {
        const std::string address = stringOf(operation, "component");
        auto* view = dynamic_cast<newui::SubView*>(scriptComponent(address, error));
        if (view == nullptr || view == workspace_->rootViewProxy()) {
            if (error.empty()) {
                error = "\"" + address + "\" is not a control that can move";
            }
            return false;
        }
        newui::View* parent = view->parent();
        if (has(operation, "parent")) {
            const std::string parentAddress = stringOf(operation, "parent");
            auto* target = dynamic_cast<newui::SubView*>(scriptComponent(parentAddress, error));
            if (target == nullptr) {
                if (error.empty()) {
                    error = "parent \"" + parentAddress + "\" is not a view";
                }
                return false;
            }
            if (target != workspace_->rootViewProxy() && !ToolboxRegistry::isContainer(target)) {
                error = "parent \"" + parentAddress + "\" can't hold controls (a view holds controls once it has a layout)";
                return false;
            }
            for (newui::View* at = target; at != nullptr; at = at->parent()) {
                if (at == view) {
                    error = "\"" + address + "\" can't go inside itself";
                    return false;
                }
            }
            parent = target;
        }
        if (parent == nullptr) {
            error = "\"" + address + "\" has no parent";
            return false;
        }
        auto* parentView = dynamic_cast<newui::SubView*>(parent);
        if (parentView == nullptr) {
            throw std::runtime_error("DesignerView::scriptMove: a design view's parent isn't a SubView");
        }
        // Before the sibling now at index, or last.
        newui::SubView* reference = parentView;
        DocumentOutlineDropDisposition disposition = DocumentOutlineDropDisposition::Into;
        const json5::value index = valueOf(operation, "index");
        if (index.is_number()) {
            std::vector<newui::SubView*> siblings;
            for (newui::SubView* sibling : parent->childViews()) {
                if (sibling != view) {
                    siblings.push_back(sibling);
                }
            }
            const double at = index.get<double>();
            if (at < 0.0) {
                error = "index must be 0 or more";
                return false;
            }
            if (static_cast<std::size_t>(at) < siblings.size()) {
                reference = siblings[static_cast<std::size_t>(at)];
                disposition = DocumentOutlineDropDisposition::Before;
            }
        } else if (!index.is_null()) {
            error = "index must be a number";
            return false;
        }
        handleOutlineDropRequested(*workspace_->documentOutlinePane(), view, reference, disposition);
        return true;
    }

    bool DesignerView::scriptArrange(const json5::value& operation, std::string& error)
    {
        std::vector<newui::SubView*> views;
        std::vector<newui::Component*> others;
        if (!scriptViews(valueOf(operation, "components"), views, others, error)) {
            return false;
        }
        if (!others.empty()) {
            error = others.front()->name() + " is not a control";
            return false;
        }
        const std::string kind = stringOf(operation, "kind");
        const std::string option = stringOf(operation, "option");
        auto pick = [&option, &error](const std::vector<std::pair<const char*, int>>& choices, int& out) {
            std::vector<std::string> names;
            for (const auto& [name, value] : choices) {
                if (option == name) {
                    out = value;
                    return true;
                }
                names.push_back(name);
            }
            error = "option " + jsonQuoted(option) + " is not one of " + joined(names);
            return false;
        };
        int choice = 0;
        if (kind == "align") {
            if (!pick({ {"left", 0}, {"center", 1}, {"right", 2}, {"top", 3}, {"middle", 4}, {"bottom", 5} }, choice)) {
                return false;
            }
            if (views.size() < 2) {
                error = "align needs two controls or more";
                return false;
            }
        } else if (kind == "distribute") {
            if (!pick({ {"horizontal", 0}, {"vertical", 1} }, choice)) {
                return false;
            }
            if (views.size() < 3) {
                error = "distribute needs three controls or more";
                return false;
            }
        } else if (kind == "matchSize") {
            if (!pick({ {"width", 0}, {"height", 1}, {"both", 2} }, choice)) {
                return false;
            }
            if (views.size() < 2) {
                error = "matchSize needs two controls or more";
                return false;
            }
        } else if (kind == "zOrder") {
            if (!pick({ {"front", 0}, {"back", 1}, {"forward", 2}, {"backward", 3} }, choice)) {
                return false;
            }
        } else {
            error = "kind " + jsonQuoted(kind) + " is not one of align, distribute, matchSize, zOrder";
            return false;
        }
        for (newui::SubView* view : views) {
            if (kind != "zOrder" && !hasFreeGeometry(view)) {
                error = scriptAddress(*view) + " is placed by its parent's layout: change its layoutParams instead";
                return false;
            }
        }
        viewDesignerController_->setSelection(views);   // the arrange commands act on the selection, the last as the anchor
        if (kind == "align") {
            static const AlignKind kinds[] = { AlignKind::Left, AlignKind::HorizontalCenter, AlignKind::Right,
                                               AlignKind::Top, AlignKind::VerticalMiddle, AlignKind::Bottom };
            alignSelection(kinds[choice]);
        } else if (kind == "distribute") {
            distributeSelection(choice == 0 ? DistributeKind::Horizontal : DistributeKind::Vertical);
        } else if (kind == "matchSize") {
            static const MatchSizeKind kinds[] = { MatchSizeKind::Width, MatchSizeKind::Height, MatchSizeKind::Both };
            matchSizeSelection(kinds[choice]);
        } else {
            static const ZOrderOp kinds[] = { ZOrderOp::BringToFront, ZOrderOp::SendToBack, ZOrderOp::BringForward,
                                              ZOrderOp::SendBackward };
            reorderSelection(kinds[choice]);
        }
        return true;
    }

    bool DesignerView::scriptOperation(const json5::value& operation, std::vector<newui::Component*>& added,
                                       std::string& error)
    {
        const std::string kind = stringOf(operation, "op");
        if (kind == "add") {
            return scriptAdd(operation, added, error);
        }
        if (kind == "set") {
            newui::Component* component = scriptComponent(stringOf(operation, "component"), error);
            const json5::value properties = valueOf(operation, "properties");
            if (component == nullptr) {
                return false;
            }
            if (!properties.is_object()) {
                error = "properties must be an object";
                return false;
            }
            for (auto [key, value] : json5::object_view(properties)) {
                if (!scriptSetProperty(*component, key, value, error)) {
                    return false;
                }
            }
            return true;
        }
        if (kind == "delete") {
            std::vector<newui::SubView*> views;
            std::vector<newui::Component*> others;
            if (!scriptViews(valueOf(operation, "components"), views, others, error)) {
                return false;
            }
            for (newui::Component* component : others) {
                const std::vector<std::string> uses = usesOf(component);
                if (!uses.empty()) {
                    error = "can't delete " + component->name() + ": " + uses.front() + " uses it";
                    return false;
                }
                selectComponent(component);
                deleteSelectedComponent();
            }
            if (!views.empty()) {
                viewDesignerController_->setSelection(views);
                deleteSelection();
            }
            return true;
        }
        if (kind == "move") {
            return scriptMove(operation, error);
        }
        if (kind == "bounds") {
            const std::string address = stringOf(operation, "component");
            auto* view = dynamic_cast<newui::SubView*>(scriptComponent(address, error));
            if (view == nullptr || view == workspace_->rootViewProxy()) {
                if (error.empty()) {
                    error = "\"" + address + "\" is not a control";
                }
                return false;
            }
            if (!hasFreeGeometry(view)) {
                error = address + " is placed by its parent's layout: change its layoutParams instead";
                return false;
            }
            const newui::Rect before = view->bounds();
            float values[] = { before.left(), before.top(), before.width(), before.height() };
            const char* const keys[] = { "x", "y", "width", "height" };
            for (std::size_t i = 0; i < 4; ++i) {
                const json5::value given = valueOf(operation, keys[i]);
                if (given.is_number()) {
                    values[i] = static_cast<float>(given.get<double>());
                } else if (!given.is_null()) {
                    error = std::string(keys[i]) + " must be a number";
                    return false;
                }
            }
            const newui::Rect after(values[0], values[1], values[2], values[3]);
            if (after.width() < 0.0f || after.height() < 0.0f) {
                error = "width and height can't be negative";
                return false;
            }
            applyBoundsChanges({ BoundsChange{ view, view->bounds(), after } }, "Move " + address);
            return true;
        }
        if (kind == "arrange") {
            return scriptArrange(operation, error);
        }
        if (kind == "select") {
            std::vector<newui::SubView*> views;
            std::vector<newui::Component*> others;
            if (!scriptViews(valueOf(operation, "components"), views, others, error)) {
                return false;
            }
            if (!others.empty() && (others.size() > 1 || !views.empty())) {
                error = "a tray component is selected on its own";
                return false;
            }
            if (!others.empty()) {
                selectComponent(others.front());
            } else {
                viewDesignerController_->setSelection(views);
            }
            return true;
        }
        error = "op " + jsonQuoted(kind) + " is not one of add, set, delete, move, bounds, arrange, select";
        return false;
    }

    DesignerView::ScriptEditResult DesignerView::scriptEdit(const json5::value& operations, const std::string& description,
                                                            const std::string& who)
    {
        ScriptEditResult result;
        if (workspace_ == nullptr || document_ == nullptr) {
            result.error = "no design is open";
            return result;
        }
        if (sourceMode_) {
            result.error = "the Designer is showing the source: switch it back to Design first";
            return result;
        }
        if (!operations.is_array() || json5::array_view(operations).empty()) {
            result.error = "operations must be a non-empty list";
            return result;
        }
        result.before = documentText();
        const std::size_t mark = undoStack_.depth();
        std::vector<newui::Component*> added;
        std::size_t number = 0;
        for (const json5::value& operation : json5::array_view(operations)) {
            ++number;
            std::string error;
            bool ok = false;
            if (!operation.is_object()) {
                error = "an operation is an object";
            } else {
                try {
                    ok = scriptOperation(operation, added, error);
                } catch (const std::exception& e) {
                    error = e.what();
                }
            }
            if (!ok) {
                undoStack_.rollbackTo(mark);
                refreshUndoRedoButtons();
                const std::string kind = operation.is_object() ? stringOf(operation, "op") : std::string();
                result.error = "operation " + std::to_string(number) + (kind.empty() ? "" : " (" + kind + ")") + ": " +
                    error + "; nothing was changed";
                return result;
            }
        }
        undoStack_.mergeSince(mark, who + ": " + (description.empty() ? std::string("edit the design") : description));
        refreshUndoRedoButtons();
        refreshSourceIfUnedited();
        for (newui::Component* component : added) {
            result.added.push_back(scriptAddress(*component));
        }
        result.after = documentText();
        result.ok = true;
        return result;
    }

    std::string DesignerView::selectionText()
    {
        if (viewDesignerController_ == nullptr || viewDesignerController_->selected().empty()) {
            if (newui::Component* chip = selectedComponent()) {
                return DesignerClipboard::serializeComponent(*chip, trayComponents());
            }
            return std::string();
        }
        std::vector<std::string> texts;
        for (newui::SubView* view : DesignerClipboard::topLevelOf(viewDesignerController_->selected())) {
            texts.push_back(DesignerClipboard::serialize(*view, trayComponents()));
        }
        return DesignerClipboard::toText(texts);
    }
}
