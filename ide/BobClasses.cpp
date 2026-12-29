#include "BobClasses.h"

#include <classmodel/diagram.h>

#include <algorithm>
#include <cctype>

namespace codetools::bobclasses
{
    namespace
    {
        using build::BobField;
        using build::BobMessage;
        using build::BobOutlineItem;
        using build::BobRange;
        using build::BobType;
        using build::BobTypeUse;
        using classmodel::TypeRef;
        using CodeToolsVsix::ByteEdit;

        constexpr const char* kExtension = "@extends";   // the end of an extension message's id
        constexpr std::size_t kIndent = 4;

        // ---- types ----

        std::string qualifiedName(const std::string& module, const std::string& space, const std::string& name)
        {
            std::string out = module;
            for (const std::string& part : { space, name })
            {
                if (!part.empty())
                {
                    out += (out.empty() ? "" : ".") + part;
                }
            }
            return out;
        }

        TypeRef named(const std::string& name, const std::string& spelling)
        {
            TypeRef ref;
            ref.kind = TypeRef::Kind::Named;
            ref.name = name;
            ref.spelling = spelling;
            return ref;
        }

        // `reference`: what the declaration says about a reference: "weak", "unowned" or "".
        TypeRef typeRef(const BobTypeUse& use, const std::string& reference, const std::function<bool(const std::string&)>& ours)
        {
            TypeRef ref;
            ref.kind = TypeRef::Kind::Other;
            ref.spelling = use.text;
            if (!use.container.empty())
            {
                ref = named(use.container, use.text);
                for (const BobTypeUse& value : use.value)
                {
                    ref.arguments.push_back(typeRef(value, std::string(), ours));   // the rules' argument 0
                }
                for (const BobTypeUse& key : use.key)
                {
                    ref.arguments.push_back(typeRef(key, std::string(), ours));
                }
            }
            else if (use.kind == "class" || use.kind == "protocol" || use.kind == "record" || use.kind == "enum")
            {
                TypeRef target = named(qualifiedName(use.module, use.space, use.name), use.name);
                const std::string id = typeId(use.module, use.space, use.name);
                if (use.resolved && ours(id))
                {
                    target.id = id;
                }
                const bool counted = use.kind == "class" || use.kind == "protocol";
                ref = named(counted && !reference.empty() ? reference : use.kind, use.text);
                ref.arguments.push_back(std::move(target));
            }
            else if (use.kind == "builtin")
            {
                ref.kind = TypeRef::Kind::Builtin;
            }
            if (use.optional)
            {
                TypeRef optional = named("?", use.text);
                optional.arguments.push_back(std::move(ref));
                return optional;
            }
            return ref;
        }

        classmodel::SourceRange rangeOf(const std::string& file, const BobRange& range, const BobRange& name)
        {
            classmodel::SourceRange out;
            out.file = file;
            out.line = name.line != 0 ? name.line : range.line;
            out.column = name.line != 0 ? name.column : range.column;
            out.firstLine = range.line;
            out.endLine = range.endLine;
            out.endColumn = range.endColumn;
            return out;
        }

        classmodel::Access accessOf(const std::string& access)
        {
            return access == "private" ? classmodel::Access::Private : access == "readable" ? classmodel::Access::Readable : classmodel::Access::Public;
        }

        // ---- text edits ----

        bool isBlank(char c)
        {
            return c == ' ' || c == '\t' || c == '\r';
        }

        std::size_t lineStart(const std::string& text, std::size_t at)
        {
            const std::size_t newline = at == 0 ? std::string::npos : text.rfind('\n', at - 1);
            return newline == std::string::npos ? 0 : newline + 1;
        }

        // Just past the line's '\n', or the end of the text.
        std::size_t nextLine(const std::string& text, std::size_t at)
        {
            const std::size_t newline = text.find('\n', at);
            return newline == std::string::npos ? text.size() : newline + 1;
        }

        std::size_t firstOnLine(const std::string& text, std::size_t line)
        {
            while (line < text.size() && isBlank(text[line]))
            {
                ++line;
            }
            return line;
        }

        bool blankLine(const std::string& text, std::size_t line)
        {
            const std::size_t first = firstOnLine(text, line);
            return first >= text.size() || text[first] == '\n';
        }

        std::string indentAt(const std::string& text, std::size_t at)
        {
            const std::size_t line = lineStart(text, at);
            return text.substr(line, firstOnLine(text, line) - line);
        }

        std::string newlineOf(const std::string& text)
        {
            return text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
        }

        struct Span
        {
            std::size_t begin = 0;
            std::size_t end = 0;
            bool wholeLines = false;
        };

        // What goes when the declaration at `range` does: its lines, a trailing comment and the comment lines directly above
        // it included, when it has them to itself; else it and the spaces beside it.
        Span spanOf(const std::string& text, const BobRange& range)
        {
            Span span{ range.offset, range.endOffset, false };
            const std::size_t line = lineStart(text, range.offset);
            std::size_t after = firstOnLine(text, range.endOffset);
            if (firstOnLine(text, line) == range.offset && (after >= text.size() || text[after] == '\n' || text[after] == '#'))
            {
                span.wholeLines = true;
                span.begin = line;
                span.end = nextLine(text, range.endOffset);
                while (span.begin > 0)
                {
                    const std::size_t above = lineStart(text, span.begin - 1);
                    const std::size_t first = firstOnLine(text, above);
                    if (text[first] != '#')
                    {
                        break;
                    }
                    span.begin = above;
                }
                return span;
            }
            if (after < text.size() && text[after] != '\n')
            {
                span.end = after;
            }
            else
            {
                while (span.begin > line && isBlank(text[span.begin - 1]))
                {
                    --span.begin;
                }
            }
            return span;
        }

        // The span with one of the blank lines around it, when it would leave two together or one before the closing brace.
        Span withoutGap(const std::string& text, Span span)
        {
            if (!span.wholeLines || span.begin == 0)
            {
                return span;
            }
            const std::size_t above = lineStart(text, span.begin - 1);
            const std::size_t first = firstOnLine(text, span.end);
            if (blankLine(text, above) && (blankLine(text, span.end) || (first < text.size() && text[first] == '}')))
            {
                span.begin = above;
            }
            return span;
        }

        // Declaration text as lines without their common indentation or line ends.
        std::vector<std::string> linesOf(const std::string& text)
        {
            std::vector<std::string> lines;
            std::size_t at = 0;
            while (at < text.size())
            {
                const std::size_t end = text.find('\n', at);
                std::string line = text.substr(at, (end == std::string::npos ? text.size() : end) - at);
                while (!line.empty() && isBlank(line.back()))
                {
                    line.pop_back();
                }
                lines.push_back(std::move(line));
                at = end == std::string::npos ? text.size() : end + 1;
            }
            // An inline declaration starts at column 0 here, and only its other lines have an indentation to take off.
            const std::size_t first = lines.size() > 1 && lines.front().find_first_not_of(" \t") == 0 ? 1 : 0;
            std::size_t common = std::string::npos;
            for (std::size_t i = first; i < lines.size(); ++i)
            {
                const std::size_t indent = lines[i].find_first_not_of(" \t");
                if (indent != std::string::npos && indent < common)
                {
                    common = indent;
                }
            }
            for (std::size_t i = first; i < lines.size(); ++i)
            {
                lines[i].erase(0, common == std::string::npos || common > lines[i].size() ? lines[i].size() : common);
            }
            return lines;
        }

        std::vector<std::string> indented(std::vector<std::string> lines)
        {
            for (std::string& line : lines)
            {
                if (!line.empty())
                {
                    line.insert(0, std::string(kIndent, ' '));
                }
            }
            return lines;
        }

        std::string joined(const std::vector<std::string>& lines, const std::string& indent, const std::string& newline)
        {
            std::string out;
            for (const std::string& line : lines)
            {
                out += (line.empty() ? std::string() : indent + line) + newline;
            }
            return out;
        }

        // Puts `lines` last inside the braces of the declaration at `range`: on lines of their own, or on its line when the
        // declaration is on one line and they are one line.
        bool insertLast(const std::string& text, const BobRange& range, const std::vector<std::string>& lines, ByteEdit& edit)
        {
            if (range.endOffset == 0 || range.endOffset > text.size() || text[range.endOffset - 1] != '}')
            {
                return false;
            }
            const std::size_t brace = range.endOffset - 1;
            const std::string newline = newlineOf(text);
            const std::string outer = indentAt(text, range.offset);
            const std::size_t line = lineStart(text, brace);
            if (firstOnLine(text, line) == brace && line > range.offset)
            {
                edit = ByteEdit{ line, 0, joined(lines, indentAt(text, brace) + std::string(kIndent, ' '), newline) };
                return true;
            }
            std::size_t from = brace;
            while (from > range.offset && isBlank(text[from - 1]))
            {
                --from;
            }
            if (lines.size() == 1)
            {
                edit = ByteEdit{ from, brace - from, " " + lines.front() + " " };
                return true;
            }
            edit = ByteEdit{ from, brace - from, newline + joined(lines, outer + std::string(kIndent, ' '), newline) + outer };
            return true;
        }

        struct Place
        {
            const BobType* type = nullptr;
            const BobOutlineItem* item = nullptr;       // the class in the outline
            const BobOutlineItem* section = nullptr;    // the member's section; null: at the class's own level
            BobRange range;                             // the member's
            bool isField = false;
            classmodel::Access access = classmodel::Access::Public;
        };

        const BobOutlineItem* outlineItem(const std::vector<BobOutlineItem>& items, const BobRange& range, const std::string& name)
        {
            for (const BobOutlineItem& item : items)
            {
                if (item.name == name && item.nameRange.offset == range.offset)
                {
                    return &item;
                }
                if (const BobOutlineItem* found = outlineItem(item.children, range, name))
                {
                    return found;
                }
            }
            return nullptr;
        }

        bool findClass(const Source& source, const std::string& classId, Place& place, std::string& error)
        {
            for (const BobType& type : source.types)
            {
                if (typeId(type) == classId)
                {
                    place.type = &type;
                    place.item = outlineItem(source.outline, type.nameRange, type.name);
                }
            }
            if (place.item != nullptr && (place.type->range.endOffset > source.text.size() || place.item->range.endOffset > source.text.size()))
            {
                error = "bob's answer isn't for this text";
                return false;
            }
            if (place.item == nullptr)
            {
                error = "the class isn't in the file any more";
                return false;
            }
            return true;
        }

        bool findMember(const Source& source, const std::string& classId, const std::string& memberId, Place& place, std::string& error)
        {
            if (!findClass(source, classId, place, error))
            {
                return false;
            }
            bool found = false;
            for (const BobField& field : place.type->fields)
            {
                if (fieldId(*place.type, field) == memberId)
                {
                    place.range = field.range;
                    place.access = accessOf(field.access);
                    place.isField = true;
                    found = true;
                }
            }
            for (const BobMessage& message : place.type->messages)
            {
                if (messageId(*place.type, message) == memberId)
                {
                    place.range = message.range;
                    place.access = accessOf(message.access);
                    found = true;
                }
            }
            if (found && place.range.endOffset > source.text.size())
            {
                error = "bob's answer isn't for this text";
                return false;
            }
            if (!found)
            {
                error = "the member isn't in the class any more";
                return false;
            }
            for (const BobOutlineItem& child : place.item->children)
            {
                if (child.kind == "section" && child.range.offset <= place.range.offset && place.range.endOffset <= child.range.endOffset)
                {
                    place.section = &child;
                }
            }
            return true;
        }

        // What to take out for the member: itself, or its whole section when nothing else is in it.
        Span removalOf(const std::string& text, const Place& place)
        {
            const Span member = spanOf(text, place.range);
            if (place.section != nullptr && place.section->children.size() == 1)
            {
                const BobRange& section = place.section->range;
                const std::size_t open = text.find('{', section.offset);
                bool empty = open != std::string::npos && open < member.end;
                for (std::size_t i = open + 1; empty && i + 1 < section.endOffset; ++i)
                {
                    empty = (i >= member.begin && i < member.end) || isBlank(text[i]) || text[i] == '\n';
                }
                if (empty)
                {
                    return withoutGap(text, spanOf(text, section));
                }
            }
            return withoutGap(text, member);
        }

        // Where a member of `access` goes: a section of that access, one that already holds its kind first; null: none.
        const BobOutlineItem* sectionFor(const BobOutlineItem& item, bool isField, classmodel::Access access, const BobOutlineItem* except)
        {
            const std::string name = classmodel::accessName(access);
            const BobOutlineItem* any = nullptr;
            const BobOutlineItem* same = nullptr;
            for (const BobOutlineItem& child : item.children)
            {
                if (child.kind != "section" || child.name != name || &child == except)
                {
                    continue;
                }
                any = &child;
                for (const BobOutlineItem& member : child.children)
                {
                    same = (member.kind == "field") == isField ? &child : same;
                }
            }
            return same != nullptr ? same : any;
        }

        bool accessFits(bool isField, classmodel::Access access, std::string& error)
        {
            if (access == classmodel::Access::Readable && !isField)
            {
                error = "only a field can be readable in bob: anyone can send a public message";
                return false;
            }
            if (access != classmodel::Access::Public && access != classmodel::Access::Readable && access != classmodel::Access::Private)
            {
                error = "bob has public, readable (fields) and private only";
                return false;
            }
            return true;
        }

        bool insertMember(const Source& source, const Place& place, bool isField, classmodel::Access access,
                          const std::vector<std::string>& lines, ByteEdit& edit)
        {
            // A record's fields and a class's public messages need no section.
            if (place.type->kind != "class" || (!isField && access == classmodel::Access::Public))
            {
                return insertLast(source.text, place.item->range, lines, edit);
            }
            if (const BobOutlineItem* section = sectionFor(*place.item, isField, access, place.section))
            {
                return insertLast(source.text, section->range, lines, edit);
            }
            const std::string name = classmodel::accessName(access);
            if (lines.size() == 1)
            {
                return insertLast(source.text, place.item->range, { name + " { " + lines.front() + " }" }, edit);
            }
            std::vector<std::string> section{ name + " {" };
            for (std::string& line : indented(lines))
            {
                section.push_back(std::move(line));
            }
            section.push_back("}");
            return insertLast(source.text, place.item->range, section, edit);
        }

        std::string trimmed(const std::string& text)
        {
            const std::size_t first = text.find_first_not_of(" \t\r\n");
            return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
        }
    }

    std::string typeId(const std::string& module, const std::string& space, const std::string& name)
    {
        return "bob:" + module + ":" + space + ":" + name;
    }

    std::string typeId(const BobType& type)
    {
        return typeId(type.module, type.space, type.name);
    }

    std::string fieldId(const BobType& type, const BobField& field)
    {
        return typeId(type) + "/" + field.name;
    }

    std::string messageId(const BobType& type, const BobMessage& message)
    {
        return typeId(type) + (message.classSide ? "/+" : "/-") + message.selector + (message.extension ? kExtension : "");
    }

    bool isExtensionId(const std::string& memberId)
    {
        const std::string end = kExtension;
        return memberId.size() > end.size() && memberId.compare(memberId.size() - end.size(), end.size(), end) == 0;
    }

    Unit unitOf(const std::string& text)
    {
        Unit unit;
        for (std::size_t line = 0; line < text.size(); line = nextLine(text, line))
        {
            std::size_t at = firstOnLine(text, line);
            if (at < text.size() && text[at] == '{')
            {
                break;   // the body: imports come before it
            }
            const auto word = [&text, &at]() {
                std::string out;
                while (at < text.size() && (std::isalnum(static_cast<unsigned char>(text[at])) != 0 || text[at] == '_' || text[at] == '.'))
                {
                    out += text[at++];
                }
                while (at < text.size() && isBlank(text[at]))
                {
                    ++at;
                }
                return out;
            };
            const std::string first = word();
            const std::string second = word();
            if (first == "import" && !second.empty())
            {
                unit.imports.push_back(second);
            }
            else if (unit.name.empty() && (first == "module" || first == "program" || first == "lib"))
            {
                unit.name = second;
            }
        }
        return unit;
    }

    std::string signatureOf(const BobMessage& message)
    {
        std::string out;
        if (message.parameters.empty())
        {
            out = message.selector;
        }
        for (const build::BobParameter& parameter : message.parameters)
        {
            // A binary message or a setter has one parameter and no keyword: the selector stands before it.
            out += (out.empty() ? "" : " ") + (parameter.keyword.empty() ? message.selector : parameter.keyword);
            out += " (" + parameter.name + ": " + parameter.type.text + ")";
        }
        if (message.returnType)
        {
            out += " -> " + message.returnType->text;
        }
        return out;
    }

    std::vector<classmodel::Type> toModel(const std::string& file, const std::vector<BobType>& types,
                                          const std::function<bool(const std::string& id)>& ours)
    {
        std::vector<classmodel::Type> out;
        for (const BobType& type : types)
        {
            classmodel::Type t;
            t.id = typeId(type);
            t.name = type.name;
            t.qualifiedName = qualifiedName(type.module, type.space, type.name);
            t.language = "bob";
            t.kind = type.kind == "protocol" ? classmodel::TypeKind::Interface
                     : type.kind == "record" ? classmodel::TypeKind::Record
                     : type.kind == "enum"   ? classmodel::TypeKind::Enum
                                             : classmodel::TypeKind::Class;
            if (type.kind == "class")
            {
                t.accessLevels = { classmodel::Access::Public, classmodel::Access::Readable, classmodel::Access::Private };
            }
            else if (type.kind != "enum")
            {
                t.accessLevels = { classmodel::Access::Public };
            }
            t.decl = rangeOf(file, type.range, type.nameRange);
            t.definition = t.decl;
            const auto addBase = [&t](const BobTypeUse& use, bool implements) {
                if (!use.resolved)
                {
                    t.baseSpellings.push_back(use.text);
                    return;
                }
                const std::string id = typeId(use.module, use.space, use.name);
                t.baseIds.push_back(id);
                t.baseNames.push_back(qualifiedName(use.module, use.space, use.name));
                if (implements)
                {
                    t.implementedIds.push_back(id);
                }
            };
            if (type.base)
            {
                addBase(*type.base, false);
            }
            for (const BobTypeUse& protocol : type.protocols)
            {
                addBase(protocol, true);
            }
            for (const BobField& field : type.fields)
            {
                classmodel::Field f;
                f.id = fieldId(type, field);
                f.name = field.name;
                f.access = accessOf(field.access);
                std::string reference;
                for (const std::string& attribute : field.type.attributes)
                {
                    reference = attribute == "weak" || attribute == "unowned" ? attribute : reference;
                }
                f.type = typeRef(field.type, reference, ours);
                f.decl = rangeOf(file, field.range, field.nameRange);
                t.fields.push_back(std::move(f));
            }
            for (const BobMessage& message : type.messages)
            {
                classmodel::Method m;
                m.id = messageId(type, message);
                m.name = message.selector;
                m.signature = signatureOf(message);
                if (message.returnType)
                {
                    m.returns = typeRef(*message.returnType, std::string(), ours);
                }
                m.access = accessOf(message.access);
                m.isStatic = message.classSide;
                m.isPure = message.isAbstract;
                m.isOverride = message.overrides;
                m.decl = rangeOf(file, message.range, message.nameRange);
                if (!message.isAbstract)
                {
                    m.definition = m.decl;   // a bob message is declared where it is written
                }
                t.methods.push_back(std::move(m));
            }
            out.push_back(std::move(t));
        }
        return out;
    }

    bool planAccess(const Source& source, const std::string& classId, const std::string& memberId, classmodel::Access access,
                    std::vector<ByteEdit>& edits, std::string& error)
    {
        Place place;
        if (!findMember(source, classId, memberId, place, error))
        {
            return false;
        }
        if (place.type->kind != "class")
        {
            error = "only a class's members can be private in bob";
            return false;
        }
        if (isExtensionId(memberId))
        {
            error = "it is in an extends block, where every message is public";
            return false;
        }
        if (!accessFits(place.isField, access, error))
        {
            return false;
        }
        if (place.access == access)
        {
            error = std::string("it is already ") + classmodel::accessName(access);
            return false;
        }
        const Span member = spanOf(source.text, place.range);
        const std::vector<std::string> lines = linesOf(member.wholeLines
                                                           ? source.text.substr(member.begin, member.end - member.begin)
                                                           : source.text.substr(place.range.offset, place.range.endOffset - place.range.offset));
        Span removed = removalOf(source.text, place);
        ByteEdit insert;
        if (!place.isField && access == classmodel::Access::Public && place.section != nullptr && spanOf(source.text, place.section->range).wholeLines)
        {
            // Out of its section, to just after it.
            const std::size_t after = nextLine(source.text, place.section->range.endOffset);
            const std::string newline = newlineOf(source.text);
            const bool atEnd = after == source.text.size() && (after == 0 || source.text[after - 1] != '\n');
            insert = ByteEdit{ after, 0, (atEnd ? newline : std::string()) + joined(lines, indentAt(source.text, place.section->range.offset), newline) };
        }
        else if (!insertMember(source, place, place.isField, access, lines, insert))
        {
            error = "the class's text isn't as expected";
            return false;
        }
        if (insert.length == 0 && insert.offset == removed.end && removed.wholeLines && blankLine(source.text, removed.begin))
        {
            removed.begin = nextLine(source.text, removed.begin);   // it lands where it was: the gap above stays
        }
        const ByteEdit remove{ removed.begin, removed.end - removed.begin, std::string() };
        if (insert.offset < remove.offset + remove.length && remove.offset < insert.offset + insert.length)
        {
            // Both ate the spaces between them: `class A { msg go { } }`.
            const std::size_t begin = insert.offset < remove.offset ? insert.offset : remove.offset;
            const std::size_t insertEnd = insert.offset + insert.length;
            const std::size_t removeEnd = remove.offset + remove.length;
            if (begin > 0 && isBlank(source.text[begin - 1]) && !insert.text.empty() && insert.text.front() == ' ')
            {
                insert.text.erase(0, 1);
            }
            edits.push_back(ByteEdit{ begin, (insertEnd > removeEnd ? insertEnd : removeEnd) - begin, insert.text });
            return true;
        }
        edits.push_back(remove);
        edits.push_back(insert);
        if (edits[1].offset < edits[0].offset)
        {
            std::swap(edits[0], edits[1]);
        }
        return true;
    }

    bool planDelete(const Source& source, const std::string& classId, const std::string& memberId, std::vector<ByteEdit>& edits,
                    std::string& error)
    {
        Place place;
        if (!findMember(source, classId, memberId, place, error))
        {
            return false;
        }
        const Span removed = removalOf(source.text, place);
        edits.push_back(ByteEdit{ removed.begin, removed.end - removed.begin, std::string() });
        return true;
    }

    bool planAddField(const Source& source, const std::string& classId, classmodel::Access access, const std::string& declaration,
                      std::vector<ByteEdit>& edits, std::string& error)
    {
        Place place;
        if (!findClass(source, classId, place, error))
        {
            return false;
        }
        std::string text = trimmed(declaration);
        while (!text.empty() && text.back() == ';')
        {
            text = trimmed(text.substr(0, text.size() - 1));
        }
        if (text.find(':') == std::string::npos || text.find('\n') != std::string::npos)
        {
            error = "a bob field is written \"count: int32 := 0\"";
            return false;
        }
        if (place.type->kind != "class" && place.type->kind != "record")
        {
            error = "a " + place.type->kind + " has no fields";
            return false;
        }
        if (place.type->kind == "class" && !accessFits(true, access, error))
        {
            return false;
        }
        ByteEdit edit;
        if (!insertMember(source, place, true, access, { text + ";" }, edit))
        {
            error = "the class's text isn't as expected";
            return false;
        }
        edits.push_back(std::move(edit));
        return true;
    }

    bool planAddMessage(const Source& source, const std::string& classId, classmodel::Access access, const std::string& declaration,
                        std::vector<ByteEdit>& edits, std::string& error)
    {
        Place place;
        if (!findClass(source, classId, place, error))
        {
            return false;
        }
        const bool protocol = place.type->kind == "protocol";
        if (place.type->kind != "class" && !protocol)
        {
            error = "a " + place.type->kind + "'s messages go in an extends block";
            return false;
        }
        if (!protocol && !accessFits(false, access, error))
        {
            return false;
        }
        std::string text = trimmed(declaration);
        while (!text.empty() && text.back() == ';')
        {
            text = trimmed(text.substr(0, text.size() - 1));
        }
        if (text.empty() || text.find('\n') != std::string::npos)
        {
            error = "a bob message is written \"draw: (at: Point) -> bool\"";
            return false;
        }
        if (text.rfind("msg ", 0) != 0 && text.rfind("@[", 0) != 0)
        {
            text = "msg " + text;
        }
        if (text.back() != '}')
        {
            text += protocol ? ";" : " { }";
        }
        ByteEdit edit;
        if (!insertMember(source, place, false, access, { text }, edit))
        {
            error = "the class's text isn't as expected";
            return false;
        }
        edits.push_back(std::move(edit));
        return true;
    }
}
