#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <newui/rootview.h>
#include <newui/subview.h>

namespace CodeToolsVsix
{
    // Copy/paste/duplicate support for the View Designer: a control (and its whole subtree) is
    // serialized with newui's own reflection writer - the same text a saved .newui file holds - and
    // recreated from that text with the reader, so a clone carries every saved property, its
    // LayoutParams and all its children, exactly as reloading it from a file would.
    namespace DesignerClipboard
    {
        // Starts the private clipboard payload.
        inline constexpr char kMagic[] = "codetools-designer-views/1\n";

        // The MIME type the designer's copies are stored under on the system clipboard.
        const wchar_t* mimeType();

        // views minus any whose ancestor is also in views (copying a container already copies its
        // children), in the order given.
        std::vector<newui::SubView*> topLevelOf(const std::vector<newui::SubView*>& views);

        // One view's text: its runtime class, every saved property and its whole subtree. A component in `shared`
        // (the document's tray controllers/models) is written as an "@name" reference instead of in full.
        // writeDefaults: also the properties still at their defaults.
        std::string serialize(newui::SubView& view, const std::vector<newui::Component*>& shared = {},
                              bool writeDefaults = false);
        // A tray component's text, the other `shared` ones it uses as "@name".
        std::string serializeComponent(newui::Component& component, const std::vector<newui::Component*>& shared,
                                       bool writeDefaults = false);

        // What a copy carries: each text in `texts`, then the text of every `shared` component they refer to
        // (and those refer to), so a paste into another document can bring them along.
        std::vector<std::string> withReferencedComponents(std::vector<std::string> texts,
                                                          const std::vector<newui::Component*>& shared);

        // A copied text's object is a component that isn't a view (a tray controller/model).
        bool isComponentText(const std::string& text);
        // The "type" / "name" a text gives its object ("" if none).
        std::string typeInText(const std::string& text);
        std::string nameInText(const std::string& text);
        // Whether text refers to the component named name ("@name").
        bool refersTo(const std::string& text, const std::string& name);

        // A fresh, unattached, design-time-flagged view built from serialize()'s text; nullptr if the
        // text can't be read (or names a class that isn't a SubView). "@name" references resolve to `known`.
        newui::SubView* create(const std::string& text, const std::map<std::string, newui::Component*>& known = {});
        // The same for a non-view component's text.
        newui::Component* createComponent(const std::string& text, const std::map<std::string, newui::Component*>& known = {});

        // Every non-internal view in clone's subtree whose name is already taken in root has its
        // name cleared, so attaching it under root generates a fresh unique one ("button2") instead
        // of a duplicate. Internal parts (a TabControl's strip) keep their names - nothing addresses
        // them and the owning control refers to them by role. A MenuBar's menu items (not views)
        // are renamed directly when their names are taken in the document.
        void uniquifyNames(newui::SubView& clone, newui::RootView& root);

        // The readable text version put on the clipboard alongside the private format: one view's
        // JSON5, or a JSON5 array of several. fromText() reads it back (empty for anything else -
        // ordinary text, or JSON5 that isn't an object or array of objects).
        std::string toText(const std::vector<std::string>& serializedViews);
        std::vector<std::string> fromText(const std::string& text);

        // The framing that carries several serialized views in one clipboard payload.
        std::vector<std::uint8_t> pack(const std::vector<std::string>& serializedViews);
        std::vector<std::string> unpack(const std::vector<std::uint8_t>& payload);  // empty if malformed

        // The system clipboard: copy topLevelOf(views) - the private format plus text/plain
        // (toText()) - and read back the designer's own format, else views pasted in as text (empty
        // if the clipboard holds neither).
        bool copyToClipboard(const std::vector<newui::SubView*>& views, newui::View* owner);
        // Copies already serialized texts (views and/or components).
        bool copyTextsToClipboard(const std::vector<std::string>& serialized, newui::View* owner);
        // fromText (optional) says which: true when the views came from text.
        std::vector<std::string> readClipboard(bool* fromText = nullptr);
    }
}
