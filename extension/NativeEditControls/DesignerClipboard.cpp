#include "DesignerClipboard.h"
#include "MenuDesigner.h"
#include "TextEncoding.h"

#include <newui/clipboardmgr.h>
#include <newui/reflection.h>
#include <newui/reflectionio.h>
#include <newui/utils.h>

#include <algorithm>
#include <cstring>
#include <sstream>

namespace CodeToolsVsix
{
    namespace
    {

        void uniquifyRecursive(newui::SubView& view, newui::RootView& root)
        {
            if (view.isInternal()) {
                return;
            }
            const std::string name = view.name();
            if (!name.empty() && root.nameManager().isTaken(name)) {
                view.setName(std::string());
            }
            // A MenuBar's items aren't views, so nothing names them on attach - give them unique
            // names here.
            if (auto* bar = dynamic_cast<newui::MenuBar*>(&view)) {
                uniquifyMenuItemNames(bar->root(), root.nameManager());
            }
            for (newui::SubView* child : view.childViews()) {
                uniquifyRecursive(*child, root);
            }
        }
    }

    const wchar_t* DesignerClipboard::mimeType()
    {
        return L"application/x-codetools-designer-views";
    }

    std::vector<newui::SubView*> DesignerClipboard::topLevelOf(const std::vector<newui::SubView*>& views)
    {
        std::vector<newui::SubView*> result;
        for (newui::SubView* view : views) {
            bool ancestorSelected = false;
            for (const newui::View* ancestor = view->parent(); ancestor != nullptr; ancestor = ancestor->parent()) {
                if (std::find(views.begin(), views.end(), ancestor) != views.end()) {
                    ancestorSelected = true;
                    break;
                }
            }
            if (!ancestorSelected && std::find(result.begin(), result.end(), view) == result.end()) {
                result.push_back(view);
            }
        }
        return result;
    }

    namespace
    {
        // Writes one object; planning each shared component as a root of its own makes every other use of it a
        // "@name" reference.
        std::string writeWithShared(newui::Component& object, const std::vector<newui::Component*>& shared,
                                    bool writeDefaults)
        {
            const newui::reflection::Class* clazz = newui::reflection::classinfo(typeid(object));
            if (clazz == nullptr) {
                return std::string();
            }
            void* instance = dynamic_cast<void*>(&object);
            newui::reflection::ObjectWriter writer;
            writer.setWriteDefaults(writeDefaults);
            for (newui::Component* component : shared) {
                const newui::reflection::Class* sharedClass = newui::reflection::classinfo(typeid(*component));
                if (component != &object && sharedClass != nullptr && !component->name().empty()) {
                    writer.plan(sharedClass, dynamic_cast<void*>(component));
                }
            }
            writer.plan(clazz, instance);
            clazz->write(instance, &writer, std::string());
            return json5::to_string(writer.doc);
        }

        // A top-level string key of text's object ("" if none).
        std::string stringKeyInText(const std::string& text, const char* key)
        {
            json5::document doc;
            if (text.empty() || json5::from_string(text, doc) || !doc.is_object()) {
                return std::string();
            }
            json5::object_view root(doc);
            auto it = root.find(key);
            return it != root.end() && (*it).second.is_string() ? std::string((*it).second.get_c_str("")) : std::string();
        }

        template<typename T>
        T* readObject(const std::string& text, const std::map<std::string, newui::Component*>& known)
        {
            if (text.empty()) {
                return nullptr;
            }
            newui::reflection::ObjectReader reader;
            if (json5::from_string(text, reader.doc)) {
                return nullptr;   // non-zero: a parse error
            }
            reader.setDesignMode(true);   // the loaded objects come back design-time flagged, like a Load
            for (const auto& [name, component] : known) {
                reader.addKnownComponent(name, component);
            }
            return reader.readNew<T>();
        }
    }

    std::string DesignerClipboard::serialize(newui::SubView& view, const std::vector<newui::Component*>& shared,
                                             bool writeDefaults)
    {
        return writeWithShared(view, shared, writeDefaults);
    }

    std::string DesignerClipboard::serializeComponent(newui::Component& component, const std::vector<newui::Component*>& shared,
                                                      bool writeDefaults)
    {
        return writeWithShared(component, shared, writeDefaults);
    }

    std::vector<std::string> DesignerClipboard::withReferencedComponents(std::vector<std::string> texts,
                                                                         const std::vector<newui::Component*>& shared)
    {
        std::vector<const newui::Component*> carried;
        for (std::size_t i = 0; i < texts.size(); ++i) {
            for (newui::Component* component : shared) {
                if (component->name().empty() || std::find(carried.begin(), carried.end(), component) != carried.end()) {
                    continue;
                }
                if (nameInText(texts[i]) == component->name() && isComponentText(texts[i])) {
                    carried.push_back(component);   // copied itself
                    continue;
                }
                if (refersTo(texts[i], component->name())) {
                    carried.push_back(component);
                    texts.push_back(serializeComponent(*component, shared));   // looked through in turn
                }
            }
        }
        return texts;
    }

    std::string DesignerClipboard::typeInText(const std::string& text)
    {
        return stringKeyInText(text, "type");
    }

    std::string DesignerClipboard::nameInText(const std::string& text)
    {
        return stringKeyInText(text, "name");
    }

    bool DesignerClipboard::isComponentText(const std::string& text)
    {
        const newui::reflection::Class* clazz = newui::reflection::classinfo(typeInText(text));
        const newui::reflection::Class* viewClass = newui::reflection::classinfo(std::type_index(typeid(newui::View)));
        const newui::reflection::Class* componentClass = newui::reflection::classinfo(std::type_index(typeid(newui::Component)));
        return clazz != nullptr && viewClass != nullptr && componentClass != nullptr &&
               clazz->isOrDerivesFrom(componentClass) && !clazz->isOrDerivesFrom(viewClass);
    }

    bool DesignerClipboard::refersTo(const std::string& text, const std::string& name)
    {
        return !name.empty() && text.find("\"@" + name + "\"") != std::string::npos;
    }

    newui::Component* DesignerClipboard::createComponent(const std::string& text,
                                                         const std::map<std::string, newui::Component*>& known)
    {
        if (!isComponentText(text)) {
            return nullptr;
        }
        return readObject<newui::Component>(text, known);
    }

    newui::SubView* DesignerClipboard::create(const std::string& text, const std::map<std::string, newui::Component*>& known)
    {
        newui::View* view = isComponentText(text) ? nullptr : readObject<newui::View>(text, known);
        auto* sub = dynamic_cast<newui::SubView*>(view);
        if (sub == nullptr && view != nullptr) {
            view->free();
        }
        return sub;
    }

    void DesignerClipboard::uniquifyNames(newui::SubView& clone, newui::RootView& root)
    {
        // Menu item names in the document are only reserved once their bar is opened in the menu
        // designer - reserve them all now so the copy can't reuse one.
        reserveMenuItemNames(root, root.nameManager());
        uniquifyRecursive(clone, root);
    }

    std::string DesignerClipboard::toText(const std::vector<std::string>& serializedViews)
    {
        if (serializedViews.size() == 1) {
            return serializedViews.front();
        }
        std::string out = "[\n";
        for (std::size_t i = 0; i < serializedViews.size(); ++i) {
            out += serializedViews[i];
            out += i + 1 < serializedViews.size() ? ",\n" : "\n";
        }
        out += "]\n";
        return out;
    }

    std::vector<std::string> DesignerClipboard::fromText(const std::string& text)
    {
        json5::document doc;
        if (text.empty() || json5::from_string(text, doc)) {
            return {};
        }
        if (doc.is_object()) {
            return { text };
        }
        std::vector<std::string> views;
        if (doc.is_array()) {
            for (const json5::value& element : json5::array_view(doc)) {
                if (!element.is_object()) {
                    return {};
                }
                std::ostringstream os;
                json5::to_stream(os, element, json5::writer_params(), 0);
                views.push_back(os.str());
            }
        }
        return views;
    }

    std::vector<std::uint8_t> DesignerClipboard::pack(const std::vector<std::string>& serializedViews)
    {
        std::string out = kMagic;
        for (const std::string& view : serializedViews) {
            out += std::to_string(view.size());
            out += '\n';
            out += view;
        }
        return std::vector<std::uint8_t>(out.begin(), out.end());
    }

    std::vector<std::string> DesignerClipboard::unpack(const std::vector<std::uint8_t>& payload)
    {
        const std::size_t magicLength = sizeof(kMagic) - 1;
        std::vector<std::string> views;
        if (payload.size() < magicLength || std::memcmp(payload.data(), kMagic, magicLength) != 0) {
            return views;
        }
        std::size_t pos = magicLength;
        while (pos < payload.size()) {
            std::size_t lineEnd = pos;
            while (lineEnd < payload.size() && payload[lineEnd] != '\n') {
                ++lineEnd;
            }
            if (lineEnd >= payload.size() || lineEnd == pos) {
                return {};
            }
            std::size_t length = 0;
            for (std::size_t i = pos; i < lineEnd; ++i) {
                if (payload[i] < '0' || payload[i] > '9') {
                    return {};
                }
                length = length * 10 + (payload[i] - '0');
            }
            pos = lineEnd + 1;
            if (length > payload.size() - pos) {
                return {};
            }
            views.emplace_back(reinterpret_cast<const char*>(payload.data() + pos), length);
            pos += length;
        }
        return views;
    }

    bool DesignerClipboard::copyToClipboard(const std::vector<newui::SubView*>& views, newui::View* owner)
    {
        std::vector<std::string> serialized;
        for (newui::SubView* view : topLevelOf(views)) {
            std::string text = serialize(*view);
            if (!text.empty()) {
                serialized.push_back(std::move(text));
            }
        }
        return copyTextsToClipboard(serialized, owner);
    }

    bool DesignerClipboard::copyTextsToClipboard(const std::vector<std::string>& serialized, newui::View* owner)
    {
        if (serialized.empty()) {
            return false;
        }
        return newui::ClipboardManager::setMimeDataSet({
            { mimeType(), pack(serialized) },
            { L"text/plain", newui::ClipboardManager::textMimeData(newui::utf8ToUtf16(toText(serialized))) },
        }, owner);
    }

    std::vector<std::string> DesignerClipboard::readClipboard(bool* fromText)
    {
        if (fromText != nullptr) {
            *fromText = false;
        }
        std::vector<std::uint8_t> payload;
        if (newui::ClipboardManager::getMimeData(mimeType(), payload)) {
            return unpack(payload);
        }
        // No designer data - maybe views copied as text from an editor or a chat.
        std::u16string text;
        if (!newui::ClipboardManager::getText(text)) {
            return {};
        }
        if (fromText != nullptr) {
            *fromText = true;
        }
        return DesignerClipboard::fromText(newui::utf16ToUtf8(text));
    }
}
