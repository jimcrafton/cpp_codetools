#include "BobSymbols.h"

#include <cpptools/projectindex.h>

#include <filesystem>
#include <map>

namespace codetools::bobsymbols
{
    using CodeToolsVsix::SymbolUsePlace;

    namespace
    {
        std::string pathOf(const std::string& path)
        {
            return cpptools::ProjectIndex::normalizePath(path);
        }

        std::string fileName(const std::string& path)
        {
            return std::filesystem::u8path(path).filename().u8string();
        }
    }

    CodeToolsVsix::RenameRefusal toRefusal(const build::BobRefusal& refusal)
    {
        CodeToolsVsix::RenameRefusal out;
        out.message = refusal.message;
        out.code = refusal.code;
        if (refusal.location && refusal.location->range.line > 0)
        {
            out.file = pathOf(refusal.location->path);
            out.line = refusal.location->range.line;
            out.column = refusal.location->range.column;
        }
        return out;
    }

    CodeToolsVsix::SymbolReferences toReferences(const build::BobReferences& found, const TextOf& textOf)
    {
        CodeToolsVsix::SymbolReferences out;
        std::map<std::string, std::string> texts;
        for (const build::BobReference& reference : found.references)
        {
            auto text = texts.find(reference.path);
            if (text == texts.end())
            {
                text = texts.emplace(reference.path, textOf(reference.path)).first;
            }
            SymbolUsePlace use;
            use.file = pathOf(reference.path);
            use.offset = reference.range.offset;
            use.length = reference.implied ? 0 : reference.range.endOffset - reference.range.offset;
            use.kind = CodeToolsVsix::useKindOf(reference.kind);
            use.note = reference.implied ? "not written here" : "";
            std::vector<std::pair<std::size_t, std::size_t>> parts;
            std::string written;
            for (const build::BobRange& part : reference.parts)
            {
                if (part.endOffset >= part.offset && part.endOffset <= text->second.size() && !reference.implied)
                {
                    parts.push_back({ part.offset, part.endOffset - part.offset });
                    written += text->second.substr(part.offset, part.endOffset - part.offset);
                }
            }
            CodeToolsVsix::describeUse(use, text->second, parts);
            if (!written.empty() && (out.name.empty() || reference.kind == "declaration"))
            {
                out.name = written;
            }
            out.uses.push_back(std::move(use));
        }
        CodeToolsVsix::sortUses(out.uses);
        for (const std::string& module : found.notSearched)
        {
            out.notSearched.push_back("module " + module + " (only its .bobi is known)");
        }
        for (const std::string& path : found.notAnalyzed)
        {
            out.notSearched.push_back(fileName(path) + " (bob couldn't analyze it)");
        }
        if (out.uses.empty())
        {
            out.error = CodeToolsVsix::kNoSymbol;
            out.notSearched.clear();
        }
        return out;
    }

    CodeToolsVsix::RenameStart toRenameStart(const build::BobPrepareRename& prepared)
    {
        CodeToolsVsix::RenameStart out;
        out.offset = prepared.range.offset;
        out.length = prepared.range.endOffset - prepared.range.offset;
        out.placeholder = prepared.placeholder;
        if (prepared.refusal)
        {
            out.refusal = toRefusal(*prepared.refusal);
        }
        return out;
    }

    CodeToolsVsix::SymbolRename toRename(const build::BobRename& renamed, const std::string& oldName, const std::string& newName,
                                         const TextOf& textOf)
    {
        CodeToolsVsix::SymbolRename out;
        out.oldName = oldName;
        out.newName = newName;
        if (renamed.refusal)
        {
            out.refusal = toRefusal(*renamed.refusal);
            return out;
        }
        if (renamed.files.empty())
        {
            out.refusal = CodeToolsVsix::RenameRefusal{ "nothing to change" };
            return out;
        }
        out.edit.label = "Rename " + oldName + " to " + newName;
        for (const build::BobFileEdits& file : renamed.files)
        {
            const std::string path = pathOf(file.path);
            const std::string text = textOf(file.path);
            CodeToolsVsix::ClassEditFile changed;
            changed.path = std::filesystem::u8path(path).make_preferred().wstring();
            for (const build::BobFix& edit : file.edits)
            {
                const std::size_t length = edit.range.endOffset - edit.range.offset;
                changed.edits.push_back(CodeToolsVsix::ByteEdit{ edit.range.offset, length, edit.text });
                SymbolUsePlace use;
                use.file = path;
                use.offset = edit.range.offset;
                use.length = length;
                use.note = "becomes " + edit.text;
                CodeToolsVsix::describeUse(use, text);
                out.changes.push_back(std::move(use));
            }
            out.edit.files.push_back(std::move(changed));
            out.texts[path] = text;
        }
        CodeToolsVsix::sortUses(out.changes);
        return out;
    }

    std::vector<cpptools::SemanticToken> toSemanticTokens(const std::vector<build::BobToken>& tokens)
    {
        using Kind = cpptools::SemanticKind;
        static const std::map<std::string, Kind> kinds = {
            { "class", Kind::Class },         { "protocol", Kind::Concept },    { "record", Kind::Class },
            { "enum", Kind::Enum },           { "enumCase", Kind::Enumerator }, { "alias", Kind::TypeAlias },
            { "distinctType", Kind::TypeAlias }, { "message", Kind::Method },   { "classMessage", Kind::Method },
            { "field", Kind::Field },         { "local", Kind::Local },         { "parameter", Kind::Parameter },
            { "blockParameter", Kind::Parameter }, { "constant", Kind::Global }, { "module", Kind::Namespace },
            { "namespace", Kind::Namespace },
        };
        std::vector<cpptools::SemanticToken> out;
        out.reserve(tokens.size());
        for (const build::BobToken& token : tokens)
        {
            const auto kind = kinds.find(token.kind);
            if (kind == kinds.end() || token.endOffset <= token.offset)
            {
                continue;   // a kind this IDE doesn't know yet
            }
            std::uint8_t modifiers = 0;
            const auto mark = [&modifiers](bool on, cpptools::SemanticModifier modifier) {
                modifiers = static_cast<std::uint8_t>(modifiers | (on ? modifier : 0));
            };
            mark(token.isDeclaration, cpptools::SemanticDeclaration);
            mark(token.isReadonly, cpptools::SemanticReadonly);
            mark(token.isAbstract, cpptools::SemanticVirtual);
            mark(token.kind == "classMessage", cpptools::SemanticStatic);
            out.push_back({ token.offset, token.endOffset - token.offset, kind->second, modifiers });
        }
        return out;
    }

    void addEntries(const std::string& file, const std::vector<build::BobOutlineItem>& items, const std::string& within,
                    std::vector<CodeToolsVsix::SymbolEntry>& out)
    {
        for (const build::BobOutlineItem& item : items)
        {
            const bool holder = item.kind == "unit" || item.kind == "section";   // what is in it says nothing of it
            if (!holder && item.kind != "import" && item.kind != "use" && !item.name.empty() && item.range.line > 0)
            {
                CodeToolsVsix::SymbolEntry entry;
                entry.name = item.name;
                entry.prefix = within.empty() ? std::string() : within + (item.kind == "message" ? ">>" : ".");
                entry.kind = item.kind;
                entry.file = pathOf(file);
                const build::BobRange& at = item.nameRange.line > 0 ? item.nameRange : item.range;
                entry.line = at.line;
                entry.column = at.column;
                out.push_back(std::move(entry));
            }
            addEntries(file, item.children, holder ? within : within.empty() ? item.name : within + "." + item.name, out);
        }
    }
}
