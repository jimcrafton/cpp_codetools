#include "CppSymbolQueries.h"

#include "CppRenameChecks.h"

#include <cpptools/quarantine.h>
#include <cpptools/compileflags.h>
#include <newui/utils.h>

#include <algorithm>
#include <filesystem>
#include <string_view>
#include <unordered_map>

namespace cg = cpptools_codegen;

namespace CodeToolsVsix
{
    namespace
    {
        using cpptools::ProjectIndex;

        std::string normalized(const std::string& path)
        {
            return ProjectIndex::normalizePath(path);
        }

        std::string keyOf(const std::string& path)
        {
            return newui::toLowerCase(normalized(path));
        }

        bool isUnder(const std::string& path, const std::string& folder)
        {
            std::string root = keyOf(folder);
            if (!root.empty() && root.back() != '/') {
                root += '/';
            }
            return !folder.empty() && keyOf(path).compare(0, root.size(), root) == 0;
        }

        bool isCppFile(const std::string& path)
        {
            static const char* const kinds[] = { ".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inl", ".ipp" };
            const std::string extension = newui::toLowerCase(std::filesystem::u8path(path).extension().u8string());
            return std::any_of(std::begin(kinds), std::end(kinds), [&extension](const char* kind) { return extension == kind; });
        }

        UseKind useKindOf(cpptools::ReferenceKind kind)
        {
            switch (kind) {
            case cpptools::ReferenceKind::Read: return UseKind::Read;
            case cpptools::ReferenceKind::Write: return UseKind::Write;
            case cpptools::ReferenceKind::Call: return UseKind::Call;
            case cpptools::ReferenceKind::Type: return UseKind::TypeUse;
            case cpptools::ReferenceKind::Other: break;
            }
            return UseKind::Other;
        }

        // Kinds whose "definition" is worth telling from a declaration (libclang calls every field a definition).
        bool hasDefinitions(cpptools::SymbolKind kind)
        {
            using Kind = cpptools::SymbolKind;
            return kind != Kind::Field && kind != Kind::Typedef && kind != Kind::Namespace && kind != Kind::Other;
        }

        bool isVirtual(const cpptools::IndexedSymbol& symbol)
        {
            return (symbol.flags & (cpptools::MemberVirtual | cpptools::MemberPure | cpptools::MemberOverride)) != 0;
        }

        // What follows the name in a method's USR: its parameters' types and its qualifiers. Equal: the same slot.
        std::string slotOf(const std::string& usr, const std::string& name)
        {
            const std::size_t at = usr.rfind("@F@" + name);
            return at == std::string::npos ? usr : usr.substr(at + 3);
        }

        RenameRefusal refuse(std::string message, const std::string& file = std::string(), std::size_t line = 0, std::size_t column = 0)
        {
            RenameRefusal refusal;
            refusal.message = std::move(message);
            refusal.file = file;
            refusal.line = line;
            refusal.column = column;
            return refusal;
        }

        const char* entryKind(cpptools::SymbolKind kind)
        {
            using Kind = cpptools::SymbolKind;
            switch (kind) {
            case Kind::Class:
            case Kind::ClassTemplate: return "class";
            case Kind::Struct:
            case Kind::Union: return "struct";
            case Kind::Enum: return "enum";
            case Kind::Function: return "function";
            case Kind::Method: return "method";
            case Kind::Constructor:
            case Kind::Destructor: return "constructor";
            case Kind::Field: return "field";
            case Kind::Variable: return "variable";
            case Kind::Typedef: return "type";
            default: return "";
            }
        }

        std::string firstLine(const std::string& text)
        {
            return text.substr(0, text.find('\n'));
        }
    }

    CppSymbolQueries::CppSymbolQueries(Context context) : context_(std::move(context))
    {
        std::map<std::string, std::shared_ptr<const std::string>> buffers;
        for (const auto& buffer : context_.buffers) {
            if (buffer.second != nullptr) {
                buffers[keyOf(buffer.first)] = buffer.second;
            }
        }
        context_.buffers = std::move(buffers);
        if (!context_.flags) {
            context_.flags = [](const std::string& file) { return cpptools::compileFlagsFor(file).args; };
        }
    }

    cpptools::Session& CppSymbolQueries::sessionFor(const std::string& path, const std::string& text)
    {
        if (context_.session != nullptr && keyOf(path) == keyOf(context_.sessionPath)) {
            if (!context_.session->holds(text)) {
                context_.session->update(context_.sessionPath, text, context_.sessionFlags);   // its parse lags an edit
            }
            return *context_.session;
        }
        std::unique_ptr<cpptools::Session>& own = sessions_[keyOf(path)];
        if (own == nullptr) {
            own = std::make_unique<cpptools::Session>();
        }
        if (!own->holds(text)) {
            own->update(std::filesystem::u8path(path).make_preferred().u8string(), text, context_.flags(path));
        }
        return *own;
    }

    bool CppSymbolQueries::find(const SymbolPlace& place, cpptools::SymbolAt& symbol, std::string& why)
    {
        texts_[normalized(place.path)] = place.text;
        cpptools::Session& session = sessionFor(place.path, place.text);
        // A caret just after a name is on it too.
        for (std::size_t back = 0; back < 2; ++back) {
            if (place.offset >= back && session.symbolAt(place.offset - back, symbol)) {
                return true;
            }
        }
        for (std::size_t back = 0; back < 2; ++back) {
            const std::string macro = place.offset >= back ? session.macroAt(place.offset - back) : std::string();
            if (!macro.empty()) {
                why = "'" + macro + "' is a macro: macros can't be searched for or renamed yet";
                return false;
            }
        }
        why = cpptools::Quarantine::instance().isStopped(place.path) ? "C++ analysis stopped for this file: libclang crashed" : kNoSymbol;
        return false;
    }

    SymbolList CppSymbolQueries::outline(const SymbolPlace& place)
    {
        SymbolList list;
        for (cpptools::OutlineSymbol& symbol : sessionFor(place.path, place.text).outline()) {
            SymbolEntry entry;
            entry.name = std::move(symbol.name);
            entry.prefix = symbol.container.empty() ? std::string() : symbol.container + "::";
            entry.kind = std::move(symbol.kind);
            entry.file = place.path;
            entry.line = symbol.line;
            entry.column = symbol.column;
            list.symbols.push_back(std::move(entry));
        }
        return list;
    }

    SymbolList CppSymbolQueries::everySymbol() const
    {
        SymbolList list;
        if (context_.index == nullptr) {
            list.error = "no folder is open";
            return list;
        }
        if (context_.indexing) {
            list.note = "The C++ files are still being read";
        }
        const std::shared_ptr<const cpptools::IndexSnapshot> index = context_.index->snapshot();
        std::unordered_map<std::string_view, const cpptools::IndexedSymbol*> byUsr;
        std::vector<std::string_view> order;
        for (const std::string& file : index->files()) {
            const cpptools::IndexedFile* read = index->file(file);
            if (cancelled() || read == nullptr) {
                continue;
            }
            for (const cpptools::IndexedSymbol& symbol : read->symbols) {
                if (symbol.kind == cpptools::SymbolKind::Namespace || symbol.usr.empty()) {
                    continue;
                }
                const auto [at, added] = byUsr.emplace(symbol.usr, &symbol);
                if (added) {
                    order.push_back(symbol.usr);
                } else if (symbol.isDefinition && !at->second->isDefinition) {
                    at->second = &symbol;
                }
            }
        }
        list.symbols.reserve(order.size());
        for (const std::string_view usr : order) {
            const cpptools::IndexedSymbol& symbol = *byUsr.at(usr);
            SymbolEntry entry;
            entry.name = symbol.name;
            const std::string& full = symbol.qualifiedName;
            entry.prefix = full.size() > symbol.name.size() ? full.substr(0, full.size() - symbol.name.size()) : std::string();
            entry.kind = entryKind(symbol.kind);
            entry.file = symbol.location.file;
            entry.line = symbol.location.line;
            entry.column = symbol.location.column;
            list.symbols.push_back(std::move(entry));
        }
        return list;
    }

    const std::string& CppSymbolQueries::textOf(const std::string& file)
    {
        auto found = texts_.find(file);
        if (found == texts_.end()) {
            const auto buffer = context_.buffers.find(keyOf(file));
            std::string text;
            if (buffer != context_.buffers.end()) {
                text = *buffer->second;
            } else {
                readFileText(file, text);
            }
            found = texts_.emplace(file, std::move(text)).first;
        }
        return found->second;
    }

    void CppSymbolQueries::readNow(const std::string& file)
    {
        // The place's own text, else the buffer's, else the disk's (null: the index reads it itself, byte order mark and all).
        const auto buffer = context_.buffers.find(keyOf(file));
        const std::string& text = textOf(file);
        std::string raw;
        readFileText(file, raw);
        const bool onDisk = buffer == context_.buffers.end() && raw == text;
        if (!onDisk) {
            marks_[file] = 0;
            if (!snapshot_->readText(file, text)) {
                context_.index->updateFile(file, &text);
            }
            return;
        }
        const std::string marked = "\xEF\xBB\xBF" + text;
        if (snapshot_->readText(file, text)) {
            marks_[file] = 0;
        } else {
            if (!snapshot_->readText(file, marked)) {
                context_.index->updateFile(file);
                snapshot_ = context_.index->snapshot();
            }
            marks_[file] = snapshot_->readText(file, marked) ? 3 : 0;
        }
    }

    void CppSymbolQueries::readBuffers()
    {
        if (context_.index == nullptr) {
            return;
        }
        snapshot_ = context_.index->snapshot();
        std::vector<std::string> open;
        for (const std::string& file : snapshot_->files()) {
            if (context_.buffers.count(keyOf(file)) != 0 || texts_.count(file) != 0) {
                open.push_back(file);
            }
        }
        for (const std::string& file : open) {
            if (!cancelled()) {
                readNow(file);
            }
        }
        snapshot_ = context_.index->snapshot();
    }

    void CppSymbolQueries::readFilesOf(const std::set<std::string>& usrs)
    {
        if (snapshot_ == nullptr) {
            return;
        }
        std::set<std::string> files;
        for (const std::string& usr : usrs) {
            for (const cpptools::IndexedSymbol& symbol : snapshot_->symbolsOf(usr)) {
                files.insert(symbol.location.file);
            }
            for (const cpptools::Reference& reference : snapshot_->referenceSitesTo(usr)) {
                files.insert(reference.file);
            }
        }
        for (const std::string& file : files) {
            if (marks_.count(file) == 0 && !cancelled()) {
                readNow(file);
            }
        }
        snapshot_ = context_.index->snapshot();
    }

    void CppSymbolQueries::addClassFamily(const std::string& usr, std::set<std::string>& family)
    {
        std::set<std::string> names;
        for (const cpptools::IndexedSymbol& symbol : snapshot_->symbolsOf(usr)) {
            names.insert(symbol.qualifiedName);
        }
        std::set<std::string> classes{ usr };
        for (const std::string& file : snapshot_->files()) {   // its explicit specializations
            for (const cpptools::IndexedSymbol& symbol : snapshot_->file(file)->symbols) {
                if (!symbol.templateArgs.empty() && names.count(symbol.qualifiedName) != 0) {
                    classes.insert(symbol.usr);
                }
            }
        }
        for (const std::string& each : classes) {
            family.insert(each);
            for (const cpptools::IndexedSymbol& member : snapshot_->memberSymbolsOf(each)) {
                if (member.kind == cpptools::SymbolKind::Constructor || member.kind == cpptools::SymbolKind::Destructor) {
                    family.insert(member.usr);
                }
            }
        }
    }

    void CppSymbolQueries::addVirtualFamily(const std::string& usr, std::set<std::string>& family)
    {
        const std::vector<cpptools::IndexedSymbol> own = snapshot_->symbolsOf(usr);
        if (own.empty() || !std::any_of(own.begin(), own.end(), isVirtual)) {
            return;
        }
        const std::string name = own.front().name;
        const std::string slot = slotOf(usr, name);
        // Each class's bases, and each class's method in this slot.
        std::map<std::string, std::set<std::string>> bases;
        std::map<std::string, std::set<std::string>> derived;
        std::map<std::string, std::string> methods;
        for (const std::string& file : snapshot_->files()) {
            for (const cpptools::IndexedSymbol& symbol : snapshot_->file(file)->symbols) {
                for (const std::string& base : symbol.baseUsrs) {
                    if (!base.empty()) {
                        bases[symbol.usr].insert(base);
                        derived[base].insert(symbol.usr);
                    }
                }
                if (symbol.name == name && slotOf(symbol.usr, name) == slot && isVirtual(symbol)) {
                    methods[symbol.parentUsr] = symbol.usr;
                }
            }
        }
        // Up from a method to every one it overrides, down to every one that overrides it, until nothing is new.
        std::vector<std::string> pending{ own.front().parentUsr };
        std::set<std::string> done;
        while (!pending.empty()) {
            const std::string at = pending.back();
            pending.pop_back();
            if (!done.insert(at).second) {
                continue;
            }
            family.insert(methods[at]);
            for (const auto* direction : { &bases, &derived }) {
                std::vector<std::string> walk{ at };
                std::set<std::string> seen;
                while (!walk.empty()) {
                    const std::string from = walk.back();
                    walk.pop_back();
                    const auto next = direction->find(from);
                    if (next == direction->end() || !seen.insert(from).second) {
                        continue;
                    }
                    for (const std::string& other : next->second) {
                        walk.push_back(other);
                        if (methods.count(other) != 0) {
                            pending.push_back(other);
                        }
                    }
                }
            }
        }
        family.erase(std::string());
    }

    std::set<std::string> CppSymbolQueries::familyOf(const cpptools::SymbolAt& symbol)
    {
        std::set<std::string> family{ symbol.usr };
        if (symbol.local || snapshot_ == nullptr) {
            return family;
        }
        if (symbol.isClass) {
            addClassFamily(symbol.usr, family);
        }
        addVirtualFamily(symbol.usr, family);
        for (const cpptools::SymbolAt::Overridden& base : symbol.overrides) {
            family.insert(base.usr);
        }
        return family;
    }

    void CppSymbolQueries::addFileSites(const std::string& file, const std::set<std::string>& usrs, bool references, std::vector<Site>& out)
    {
        cpptools::Session& session = sessionFor(file, textOf(file));
        for (const std::string& usr : usrs) {
            for (const cpptools::SymbolUse& use : session.usesOf(usr)) {
                if (use.declaration || references) {
                    out.push_back({ file, use.site.offset, use.declaration ? UseKind::Declaration : useKindOf(use.site.kind), use.site.inMacro });
                }
            }
        }
    }

    std::vector<CppSymbolQueries::Site> CppSymbolQueries::sitesOf(const SymbolPlace& place, const cpptools::SymbolAt& symbol,
                                                                  const std::set<std::string>& usrs)
    {
        std::vector<Site> out;
        const std::string here = normalized(place.path);
        if (symbol.local) {
            addFileSites(here, usrs, true, out);
            return out;
        }
        readFilesOf(usrs);
        bool declared = false;
        if (snapshot_ != nullptr) {
            for (const std::string& usr : usrs) {
                const std::vector<cpptools::IndexedSymbol> declarations = snapshot_->symbolsOf(usr);
                const bool alsoDeclared = std::any_of(declarations.begin(), declarations.end(),
                                                      [](const cpptools::IndexedSymbol& d) { return !d.isDefinition; });
                for (const cpptools::IndexedSymbol& d : declarations) {
                    declared = declared || usr == symbol.usr;
                    const std::string& text = textOf(d.location.file);
                    const std::size_t mark = marks_[d.location.file];
                    Site site{ d.location.file, d.location.offset >= mark ? d.location.offset - mark : 0 };
                    if ((d.flags & cpptools::MemberOverride) != 0 && (!d.isDefinition || !alsoDeclared)) {
                        site.kind = UseKind::Override;
                    } else {
                        site.kind = d.isDefinition && hasDefinitions(d.kind) ? UseKind::Definition : UseKind::Declaration;
                    }
                    site.offset += site.offset < text.size() && text[site.offset] == '~' ? 1 : 0;
                    site.inMacro = text.compare(site.offset < text.size() ? site.offset : text.size(), symbol.name.size(), symbol.name) != 0;
                    out.push_back(std::move(site));
                }
                for (const cpptools::Reference& r : snapshot_->referenceSitesTo(usr)) {
                    const std::string& text = textOf(r.file);
                    const std::size_t mark = marks_[r.file];
                    Site site{ r.file, r.site.offset >= mark ? r.site.offset - mark : 0, useKindOf(r.site.kind), r.site.inMacro };
                    site.offset += site.offset < text.size() && text[site.offset] == '~' ? 1 : 0;
                    out.push_back(std::move(site));
                }
            }
        }
        // What the index doesn't list as a declaration (an enumerator): from the files it is declared in.
        if (!declared) {
            for (const cpptools::SymbolLocation& at : symbol.declarations) {
                const std::string file = normalized(at.path);
                if (snapshot_ != nullptr && snapshot_->file(file) != nullptr && !cancelled()) {
                    addFileSites(file, usrs, false, out);
                }
            }
        }
        if (snapshot_ == nullptr || snapshot_->file(here) == nullptr) {
            addFileSites(here, usrs, true, out);
        }
        return out;
    }

    SymbolUsePlace CppSymbolQueries::useAt(const Site& site, const std::string& name)
    {
        const std::string& text = textOf(site.file);
        SymbolUsePlace use;
        use.file = site.file;
        use.offset = site.offset;
        use.kind = site.kind;
        use.note = site.inMacro ? "in a macro" : "";
        use.length = site.offset <= text.size() && text.compare(site.offset, name.size(), name) == 0 ? name.size() : 0;
        describeUse(use, text);
        return use;
    }

    SymbolReferences CppSymbolQueries::references(const SymbolPlace& place)
    {
        SymbolReferences out;
        cpptools::SymbolAt symbol;
        if (!find(place, symbol, out.error)) {
            return out;
        }
        out.name = symbol.name;
        if (!symbol.local) {
            readBuffers();
        }
        for (const Site& site : sitesOf(place, symbol, familyOf(symbol))) {
            out.uses.push_back(useAt(site, symbol.name));
        }
        sortUses(out.uses);
        if (!symbol.local) {
            if (context_.index == nullptr) {
                out.notSearched.push_back("other files (no folder is open)");
            } else if (context_.indexing) {
                out.notSearched.push_back("files the project index hasn't read yet");
            } else if (snapshot_->file(normalized(place.path)) == nullptr) {
                out.notSearched.push_back("other files outside the project index");
            }
            if (snapshot_ != nullptr) {
                for (const cpptools::Quarantine::Stopped& file : cpptools::Quarantine::instance().stopped()) {
                    if (snapshot_->file(normalized(file.path)) != nullptr) {
                        out.notSearched.push_back(std::filesystem::u8path(file.path).filename().u8string() + " (libclang crashed on it)");
                    }
                }
            }
        }
        return out;
    }

    std::optional<RenameRefusal> CppSymbolQueries::refusalFor(const SymbolPlace& place, const cpptools::SymbolAt& symbol)
    {
        if (!symbol.canRename) {
            return refuse("'" + firstLine(symbol.description) + "' can't be renamed");
        }
        if (symbol.local) {
            return std::nullopt;
        }
        for (const cpptools::SymbolLocation& at : symbol.declarations) {
            if (!isUnder(at.path, context_.folder)) {
                return refuse("'" + symbol.name + "' is declared outside the open folder", at.path, at.line, at.column);
            }
        }
        for (const cpptools::SymbolAt::Overridden& base : symbol.overrides) {
            if (!isUnder(base.location.path, context_.folder)) {
                return refuse("'" + symbol.name + "' overrides " + base.name + ", which is outside the open folder", base.location.path,
                              base.location.line, base.location.column);
            }
        }
        if (context_.index == nullptr || context_.indexing) {
            return refuse("the project is still being indexed, which finds every use: try again when it is done");
        }
        for (const cpptools::SymbolLocation& at : symbol.declarations) {
            if (!context_.index->hasFile(at.path)) {
                return refuse("'" + symbol.name + "' is declared in a file the project index leaves out", at.path, at.line, at.column);
            }
        }
        if (!context_.index->hasFile(place.path)) {
            return refuse("this file isn't in the project index, which finds every use");
        }
        return std::nullopt;
    }

    RenameStart CppSymbolQueries::prepareRename(const SymbolPlace& place)
    {
        RenameStart start;
        cpptools::SymbolAt symbol;
        std::string why;
        if (!find(place, symbol, why)) {
            start.refusal = refuse(why);
            return start;
        }
        start.refusal = refusalFor(place, symbol);
        start.offset = symbol.nameOffset;
        start.length = symbol.name.size();
        start.placeholder = symbol.name;
        return start;
    }

    std::optional<RenameRefusal> CppSymbolQueries::collision(const cpptools::SymbolAt& symbol, const std::string& newName)
    {
        const std::set<std::string> family = familyOf(symbol);
        // The scopes the names are in: their classes with the classes above and below them, or the namespace.
        std::set<std::string> scopes;
        bool member = false;
        for (const std::string& usr : family) {
            for (const cpptools::IndexedSymbol& s : snapshot_->symbolsOf(usr)) {
                if (s.kind != cpptools::SymbolKind::Constructor && s.kind != cpptools::SymbolKind::Destructor) {
                    scopes.insert(s.parentUsr);
                    member = member || s.access != cpptools::Access::None;
                }
            }
        }
        if (scopes.empty()) {
            return std::nullopt;   // an enumerator: the session's check knows its scope
        }
        const auto callable = [](const cpptools::IndexedSymbol& s) {
            return s.kind == cpptools::SymbolKind::Function || s.kind == cpptools::SymbolKind::Method;
        };
        const std::vector<cpptools::IndexedSymbol> own = snapshot_->symbolsOf(symbol.usr);
        const bool ownCallable = !own.empty() && callable(own.front());
        if (member) {
            for (const bool up : { true, false }) {
                std::set<std::string> reached = scopes;
                bool grew = true;
                while (grew) {
                    grew = false;
                    for (const std::string& file : snapshot_->files()) {
                        for (const cpptools::IndexedSymbol& s : snapshot_->file(file)->symbols) {
                            for (const std::string& base : s.baseUsrs) {
                                if (!base.empty() && reached.count(up ? s.usr : base) != 0) {
                                    grew = reached.insert(up ? base : s.usr).second || grew;
                                }
                            }
                        }
                    }
                }
                scopes.insert(reached.begin(), reached.end());
            }
        }
        for (const std::string& file : snapshot_->files()) {
            for (const cpptools::IndexedSymbol& s : snapshot_->file(file)->symbols) {
                if (s.name != newName || family.count(s.usr) != 0 || scopes.count(s.parentUsr) == 0) {
                    continue;
                }
                // Free functions may share a name; a member of a base or derived class would hide or override.
                if (!member && ownCallable && callable(s) && slotOf(s.usr, newName) != newName + slotOf(symbol.usr, symbol.name).substr(symbol.name.size())) {
                    continue;
                }
                return refuse("there is already a '" + s.qualifiedName + "'", s.location.file, s.location.line, s.location.column);
            }
        }
        return std::nullopt;
    }

    SymbolRename CppSymbolQueries::rename(const SymbolPlace& place, const std::string& newName)
    {
        SymbolRename out;
        out.newName = newName;
        cpptools::SymbolAt symbol;
        std::string why;
        if (!find(place, symbol, why)) {
            out.refusal = refuse(why);
            return out;
        }
        out.oldName = symbol.name;
        out.refusal = refusalFor(place, symbol);
        if (out.refusal) {
            return out;
        }
        SymbolUsePlace here;
        here.offset = symbol.nameOffset;
        describeUse(here, place.text);
        const std::string invalid = cg::identifierProblem(newName);
        if (!invalid.empty() || newName == symbol.name) {
            out.refusal = refuse(invalid.empty() ? "that is its name already" : invalid, normalized(place.path), here.line, here.column);
            return out;
        }
        const std::string conflict = sessionFor(place.path, place.text).renameConflict(symbol.nameOffset, newName);
        if (!conflict.empty()) {
            out.refusal = refuse(conflict, normalized(place.path), here.line, here.column);
            return out;
        }
        if (!symbol.local) {
            readBuffers();
            out.refusal = collision(symbol, newName);
            if (out.refusal) {
                return out;
            }
        }

        const std::set<std::string> family = familyOf(symbol);
        const std::vector<Site> sites = sitesOf(place, symbol, family);
        CppRenameToCheck check;
        std::vector<cg::NameSite> names;
        for (const Site& site : sites) {
            const SymbolUsePlace use = useAt(site, symbol.name);
            check.texts[site.file] = textOf(site.file);
            if (!isUnder(site.file, context_.folder) && !symbol.local) {
                out.refusal = refuse("'" + symbol.name + "' is used outside the open folder", site.file, use.line, use.column);
                return out;
            }
            names.push_back({ site.file, site.offset, use.line, use.column, site.inMacro });
        }
        const cg::ProjectEditResult planned = cg::planRename(check.texts, names, symbol.name, newName);
        if (!planned.ok || planned.files.empty()) {
            out.refusal = refuse(planned.ok ? "no use of '" + symbol.name + "' can be changed" : planned.error);
            return out;
        }

        // One edit a place, so the rest of each file stays as it is in its editor.
        std::set<std::string> changedFiles;
        for (const cg::FileText& file : planned.files) {
            changedFiles.insert(file.path);
        }
        for (const Site& site : sites) {
            SymbolUsePlace use = useAt(site, symbol.name);
            if (!site.inMacro && use.length != 0) {
                out.changes.push_back(std::move(use));
            }
        }
        sortUses(out.changes);
        for (const std::string& path : changedFiles) {
            ClassEditFile file;
            file.path = std::filesystem::u8path(path).make_preferred().wstring();
            for (const SymbolUsePlace& use : out.changes) {
                if (use.file == path) {
                    file.edits.push_back(ByteEdit{ use.offset, use.length, newName });
                }
            }
            out.texts[path] = textOf(path);
            out.edit.files.push_back(std::move(file));
        }

        // Uses the index can't see (through a template parameter, in a file it doesn't read): said, not changed.
        check.leftovers = planned.unreached;
        if (!symbol.local && snapshot_ != nullptr) {
            std::vector<std::string> scanned = snapshot_->files();
            if (scanned.size() > kMaxScannedFiles) {
                scanned.resize(kMaxScannedFiles);
            }
            for (const std::string& file : scanned) {
                if (cancelled()) {
                    out.refusal = refuse("cancelled");
                    return out;
                }
                const std::string& text = textOf(file);
                if (text.find(symbol.name) != std::string::npos) {
                    check.texts[file] = text;
                }
            }
            // A plain word says little about a name others use too: only when nothing else in the project has it.
            bool shared = false;
            for (const std::string& file : scanned) {
                for (const cpptools::IndexedSymbol& s : snapshot_->file(file)->symbols) {
                    shared = shared || (s.name == symbol.name && family.count(s.usr) == 0);
                }
            }
            if (!shared) {
                const std::vector<cg::Unreached> more = cg::uncoveredUses(check.texts, scanned, names, symbol.name);
                check.leftovers.insert(check.leftovers.end(), more.begin(), more.end());
            }
            std::size_t listed = 0;
            for (const std::string& file : context_.unindexed ? context_.unindexed() : std::vector<std::string>()) {
                const std::string path = normalized(file);
                const std::string& text = textOf(path);
                const std::size_t at = findName(text, symbol.name, 0);
                if (at == std::string::npos || listed >= kMaxUnindexedListed) {
                    continue;
                }
                SymbolUsePlace use;
                use.offset = at;
                describeUse(use, text);
                check.texts[path] = text;
                check.leftovers.push_back({ path, use.line, use.column, "not renamed: " + std::filesystem::u8path(path).filename().u8string() +
                                                                             " isn't in the index (it may use '" + symbol.name + "')" });
                ++listed;
            }
        }
        for (const cg::Unreached& left : check.leftovers) {
            out.notes.push_back(left.message);
        }
        out.edit.label = "Rename " + symbol.name + " to " + newName;
        check.nearFile = normalized(symbol.declarations.empty() ? place.path : symbol.declarations.front().path);
        check.oldName = symbol.name;
        check.changed = planned.files;
        for (const cg::Unreached& left : planned.unreached) {
            check.alsoCompiled.push_back(left.file);
        }
        check.flags = context_.flags;
        addCppRenameChecks(out.edit, check);
        return out;
    }
}
