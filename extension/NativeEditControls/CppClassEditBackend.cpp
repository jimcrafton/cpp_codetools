#include "CppClassEditBackend.h"

#include "ExplorerClasses.h"

#include <classmodel/codeindex.h>
#include <cpptools_codegen/classbody.h>
#include <cpptools_codegen/memberedits.h>

#include <newui/utils.h>

#include <filesystem>
#include <map>
#include <set>

namespace CodeToolsVsix
{
    namespace
    {
        namespace cg = cpptools_codegen;
        namespace fs = std::filesystem;
        using Access = classmodel::Access;

        std::wstring wide(const std::string& path)
        {
            return fs::u8path(path).make_preferred().wstring();
        }

        std::string key(const std::string& path)
        {
            return newui::toLowerCase(fs::u8path(path).lexically_normal().generic_u8string());
        }

        bool sameFile(const std::string& a, const std::string& b)
        {
            return !a.empty() && key(a) == key(b);
        }

        const char* word(Access access)
        {
            switch (access) {
            case Access::Public: return "public";
            case Access::Protected: return "protected";
            case Access::Private: return "private";
            default: return "";
            }
        }

        cg::MemberAccess toCodegen(Access access)
        {
            switch (access) {
            case Access::Public: return cg::MemberAccess::Public;
            case Access::Protected: return cg::MemberAccess::Protected;
            default: return cg::MemberAccess::Private;
            }
        }

        Access fromCodegen(cg::MemberAccess access)
        {
            switch (access) {
            case cg::MemberAccess::Public: return Access::Public;
            case cg::MemberAccess::Protected: return Access::Protected;
            default: return Access::Private;
            }
        }

        std::string headerOf(const classmodel::Type& type)
        {
            return type.definition ? type.definition->file : type.decl.file;
        }

        cg::ClassTarget classTarget(const classmodel::Type& type)
        {
            cg::ClassTarget t;
            t.name = type.name;
            t.line = type.definition ? type.definition->line : type.decl.line;
            t.qualifiedName = type.qualifiedName;
            return t;
        }

        const classmodel::Field* fieldOf(const classmodel::Type& type, const std::string& id)
        {
            for (const classmodel::Field& f : type.fields) {
                if (f.id == id) {
                    return &f;
                }
            }
            return nullptr;
        }

        const classmodel::Method* methodOf(const classmodel::Type& type, const std::string& id)
        {
            for (const classmodel::Method& m : type.methods) {
                if (m.id == id) {
                    return &m;
                }
            }
            return nullptr;
        }

        // A member as the planners find it; false when the class has no member with that id.
        bool memberTarget(const classmodel::Type& type, const std::string& id, const std::string& source, cg::MemberTarget& out)
        {
            out.owner = classTarget(type);
            if (const classmodel::Field* f = fieldOf(type, id)) {
                out.name = f->name;
                out.line = f->decl.line;
                out.isMethod = false;
                return true;
            }
            if (const classmodel::Method* m = methodOf(type, id)) {
                out.name = m->name;
                out.line = m->decl.line;
                out.isMethod = true;
                out.definitionLine = m->definition && sameFile(m->definition->file, source) ? m->definition->line : 0;
                return true;
            }
            return false;
        }

        // After the class's last definition in the source file.
        cg::DefinitionPlace placeIn(const classmodel::Type& type, const std::string& source)
        {
            cg::DefinitionPlace place;
            for (const classmodel::Method& m : type.methods) {
                if (m.definition && sameFile(m.definition->file, source) && m.definition->line > place.afterLine) {
                    place.afterName = m.name;
                    place.afterLine = m.definition->line;
                }
            }
            return place;
        }

        const std::string* textIn(const EditCheckInput& input, const std::string& path)
        {
            for (const auto& file : input.files) {
                if (sameFile(newui::wideToUtf8(file.first), path)) {
                    return &file.second;
                }
            }
            return nullptr;
        }

        // Every base of `id`, transitively, by id.
        std::set<std::string> basesOf(const ClassSnapshot& classes, const std::string& id)
        {
            std::set<std::string> out;
            std::vector<std::string> pending{ id };
            while (!pending.empty()) {
                const classmodel::Type* t = classes.find(pending.back());
                pending.pop_back();
                if (t == nullptr) {
                    continue;
                }
                for (const std::string& base : t->baseIds) {
                    if (out.insert(base).second) {
                        pending.push_back(base);
                    }
                }
            }
            return out;
        }

        // The class code at a reference belongs to: its own id, or the class of the method it is in.
        std::string classAt(const classmodel::CodeIndex& index, const ClassSnapshot* classes, const classmodel::CodeReference& ref)
        {
            const classmodel::CodeDeclaration d = index.enclosing(ref.file, ref.offset);
            if (d.id.empty()) {
                return std::string();
            }
            if (d.kind == classmodel::DeclarationKind::Type) {
                return d.id;
            }
            if (d.kind == classmodel::DeclarationKind::Method) {
                return d.parentId;
            }
            (void)classes;
            return std::string();
        }

        // Classes enclosing `id` (itself, then the classes it is nested in).
        std::vector<std::string> nesting(const classmodel::CodeIndex& index, const std::string& id)
        {
            std::vector<std::string> out;
            std::string at = id;
            std::set<std::string> seen;
            while (!at.empty() && seen.insert(at).second) {
                out.push_back(at);
                const std::vector<classmodel::CodeDeclaration> decls = index.declarationsOf(at);
                at = decls.empty() ? std::string() : decls.front().parentId;
            }
            return out;
        }

        // What the checks of one edit know about the member, captured when it is planned.
        struct Subject
        {
            std::string classId;
            std::string className;
            std::string qualifiedName;
            std::string header;
            cg::MemberTarget target;
            std::string memberId;
            bool isField = false;
            Access before = Access::None;
            std::vector<std::string> fieldsBefore;   // the class's field order before the edit
            std::string overridden;                  // the base method it overrides ("Shape::draw"), if any
            Access overriddenAccess = Access::None;
        };

        EditDiagnostic note(const Subject& s, std::size_t line, std::string message)
        {
            EditDiagnostic d;
            d.path = wide(s.header);
            d.line = line;
            d.isError = false;
            d.message = std::move(message);
            d.symbolId = s.memberId;
            return d;
        }

        // Where the member's declaration is now (its name's line), 0 if gone.
        std::size_t lineNow(const std::string& header, const Subject& s)
        {
            const cg::ClassBody body = cg::scanClass(header, s.target.owner.name, s.target.owner.line);
            const int i = body.find(s.target.name, s.target.line, s.target.isMethod);
            return i < 0 ? 0 : body.items[static_cast<std::size_t>(i)].line;
        }

        // Uses that lose access: references from outside the class (and its friends), or from derived classes when it
        // is private. One error per use.
        std::vector<EditDiagnostic> accessCheck(const Subject& s, const EditCheckInput& input)
        {
            std::vector<EditDiagnostic> out;
            const std::string* header = textIn(input, s.header);
            cg::MemberAccess nowCg = cg::MemberAccess::Public;
            if (header == nullptr || input.index == nullptr || !cg::memberAccessNow(*header, s.target, nowCg)) {
                return out;
            }
            const Access now = fromCodegen(nowCg);
            if (now == Access::Public) {
                return out;
            }
            const std::vector<std::string> friends = cg::friendsOf(*header, s.target.owner);
            for (const classmodel::CodeReference& ref : input.index->referencesTo(s.memberId)) {
                if (input.cancelled()) {
                    return {};
                }
                const std::string owner = classAt(*input.index, input.classes.get(), ref);
                bool allowed = false;
                const std::vector<std::string> chain = owner.empty() ? std::vector<std::string>() : nesting(*input.index, owner);
                for (const std::string& c : chain) {
                    allowed = allowed || c == s.classId;
                }
                std::string where;
                const classmodel::CodeDeclaration at = input.index->enclosing(ref.file, ref.offset);
                where = at.qualifiedName;
                for (const std::string& f : friends) {
                    for (const std::string& c : chain) {
                        const classmodel::Type* t = input.classes != nullptr ? input.classes->find(c) : nullptr;
                        allowed = allowed || (t != nullptr && (t->name == f || t->qualifiedName == f));
                    }
                    allowed = allowed || (!at.name.empty() && (at.name == f || at.qualifiedName == f));
                }
                if (!allowed && now == Access::Protected && input.classes != nullptr) {
                    for (const std::string& c : chain) {
                        allowed = allowed || basesOf(*input.classes, c).count(s.classId) != 0;
                    }
                }
                if (allowed) {
                    continue;
                }
                EditDiagnostic d;
                d.path = wide(ref.file);
                d.line = ref.line;
                d.column = ref.column;
                d.isError = true;
                d.message = "'" + s.target.name + "' is " + word(now) + " in " + s.className +
                            (where.empty() ? std::string() : ": used in " + where);
                d.symbolId = s.memberId;
                out.push_back(std::move(d));
            }
            return out;
        }

        // The notes: a field moved (layout), a data member made public, an override's access changed.
        std::vector<EditDiagnostic> accessNotes(const Subject& s, const EditCheckInput& input)
        {
            std::vector<EditDiagnostic> out;
            const std::string* header = textIn(input, s.header);
            cg::MemberAccess nowCg = cg::MemberAccess::Public;
            if (header == nullptr || !cg::memberAccessNow(*header, s.target, nowCg)) {
                return out;
            }
            const Access now = fromCodegen(nowCg);
            const std::size_t line = lineNow(*header, s);
            if (s.isField && now == Access::Public && s.before != Access::Public) {
                out.push_back(note(s, line, "'" + s.target.name + "' is a public data member now"));
            }
            if (!s.overridden.empty() && now != s.overriddenAccess) {
                out.push_back(note(s, line, "'" + s.target.name + "' overrides " + s.overridden + ", which is " +
                                                word(s.overriddenAccess)));
            }
            return out;
        }

        std::vector<EditDiagnostic> layoutNote(const Subject& s, const EditCheckInput& input)
        {
            std::vector<EditDiagnostic> out;
            const std::string* header = textIn(input, s.header);
            if (header == nullptr) {
                return out;
            }
            if (cg::fieldOrder(*header, s.target.owner) != s.fieldsBefore) {
                out.push_back(note(s, lineNow(*header, s), "the layout of " + s.className + " changed: '" + s.target.name +
                                                               "' moved (size, padding and initialization order follow declaration order)"));
            }
            return out;
        }

        // A method no longer virtual while derived classes still declare it.
        std::vector<EditDiagnostic> virtualNote(const Subject& s, const EditCheckInput& input)
        {
            std::vector<EditDiagnostic> out;
            const std::string* header = textIn(input, s.header);
            if (header == nullptr || input.classes == nullptr) {
                return out;
            }
            const std::string decl = cg::memberDeclaration(*header, s.target);
            if (decl.empty()) {
                return out;
            }
            for (const cg::SourceToken& t : cg::tokenizeCpp(decl)) {
                if (decl.compare(t.begin, t.end - t.begin, "virtual") == 0 && t.end - t.begin == 7) {
                    return out;
                }
            }
            std::vector<std::string> overriders;
            for (const auto& entry : input.classes->types) {
                if (basesOf(*input.classes, entry.first).count(s.classId) == 0) {
                    continue;
                }
                for (const classmodel::Method& m : entry.second->methods) {
                    if (m.name == s.target.name) {
                        overriders.push_back(entry.second->qualifiedName + "::" + m.name);
                        break;
                    }
                }
            }
            if (!overriders.empty()) {
                std::string list;
                for (const std::string& o : overriders) {
                    list += (list.empty() ? "" : ", ") + o;
                }
                out.push_back(note(s, lineNow(*header, s), "'" + s.target.name + "' is no longer virtual, but " + list +
                                                               (overriders.size() == 1 ? " overrides it" : " override it")));
            }
            return out;
        }

        std::string toggleName(MemberEditRequest::Toggle toggle)
        {
            switch (toggle) {
            case MemberEditRequest::Toggle::Virtual: return "virtual";
            case MemberEditRequest::Toggle::Const: return "const";
            case MemberEditRequest::Toggle::Static: return "static";
            case MemberEditRequest::Toggle::Override: return "override";
            default: return "pure (= 0)";
            }
        }

        cg::MethodToggle toCodegen(MemberEditRequest::Toggle toggle)
        {
            switch (toggle) {
            case MemberEditRequest::Toggle::Virtual: return cg::MethodToggle::Virtual;
            case MemberEditRequest::Toggle::Const: return cg::MethodToggle::Const;
            case MemberEditRequest::Toggle::Static: return cg::MethodToggle::Static;
            case MemberEditRequest::Toggle::Override: return cg::MethodToggle::Override;
            default: return cg::MethodToggle::Pure;
            }
        }

        // Params of a signature, for telling overloads apart: the text from the name's '(' on, names left in.
        std::size_t paramCount(const std::string& signature)
        {
            const std::size_t open = signature.find('(');
            const std::size_t close = signature.rfind(')');
            if (open == std::string::npos || close == std::string::npos || close <= open + 1) {
                return 0;
            }
            const std::string inside = signature.substr(open + 1, close - open - 1);
            if (inside.find_first_not_of(" void") == std::string::npos) {
                return 0;
            }
            std::size_t count = 1;
            int depth = 0;
            for (char c : inside) {
                if (c == '<' || c == '(') {
                    ++depth;
                } else if (c == '>' || c == ')') {
                    --depth;
                } else if (c == ',' && depth == 0) {
                    ++count;
                }
            }
            return count;
        }

        bool sameSlot(const classmodel::Method& a, const classmodel::Method& b)
        {
            return a.name == b.name && a.isConst == b.isConst && paramCount(a.signature) == paramCount(b.signature);
        }

        // The base method a method overrides (nearest base first).
        const classmodel::Method* overriddenBy(const ClassSnapshot& classes, const classmodel::Type& type,
                                               const classmodel::Method& method, const classmodel::Type** base)
        {
            std::vector<std::string> pending(type.baseIds.begin(), type.baseIds.end());
            std::set<std::string> seen;
            for (std::size_t i = 0; i < pending.size(); ++i) {
                if (!seen.insert(pending[i]).second) {
                    continue;
                }
                const classmodel::Type* b = classes.find(pending[i]);
                if (b == nullptr) {
                    continue;
                }
                for (const classmodel::Method& m : b->methods) {
                    if ((m.isVirtual || m.isPure) && sameSlot(m, method)) {
                        *base = b;
                        return &m;
                    }
                }
                pending.insert(pending.end(), b->baseIds.begin(), b->baseIds.end());
            }
            return nullptr;
        }
    }

    std::string CppClassEditBackend::sourceFileOf(const classmodel::Type& type, const EditContext& context)
    {
        const std::string header = headerOf(type);
        std::map<std::string, std::pair<std::size_t, std::string>> counts;
        for (const classmodel::Method& m : type.methods) {
            if (m.definition && !m.definition->file.empty() && !sameFile(m.definition->file, header)) {
                auto& c = counts[key(m.definition->file)];
                ++c.first;
                c.second = m.definition->file;
            }
        }
        std::string best;
        std::size_t bestCount = 0;
        for (const auto& entry : counts) {
            if (entry.second.first > bestCount) {
                best = entry.second.second;
                bestCount = entry.second.first;
            }
        }
        if (!best.empty()) {
            return best;
        }
        for (const char* ext : { ".cpp", ".cc", ".cxx" }) {
            const fs::path candidate = fs::u8path(header).replace_extension(ext);
            std::error_code ignored;
            if (fs::exists(candidate, ignored) || (context.textOf && !context.textOf(candidate.wstring()).empty())) {
                return candidate.generic_u8string();
            }
        }
        return std::string();
    }

    std::string CppClassEditBackend::notEditable(const classmodel::Type& owner, const std::string& memberId) const
    {
        classmodel::Origin origin = classmodel::Origin::Source;
        if (const classmodel::Field* f = fieldOf(owner, memberId)) {
            origin = f->origin;
        } else if (const classmodel::Method* m = methodOf(owner, memberId)) {
            origin = m->origin;
        }
        switch (origin) {
        case classmodel::Origin::Macro: return "it comes from a macro expansion: edit the macro";
        case classmodel::Origin::Conditional: return "it is inside an #if branch: edit the text";
        case classmodel::Origin::Generated: return "it is generated code";
        default: return std::string();
        }
    }

    std::vector<std::pair<std::string, std::string>> CppClassEditBackend::overridable(const ClassSnapshot& classes,
                                                                                    const std::string& classId) const
    {
        std::vector<std::pair<std::string, std::string>> out;
        const classmodel::Type* type = classes.find(classId);
        if (type == nullptr) {
            return out;
        }
        std::vector<const classmodel::Method*> taken;
        for (const classmodel::Method& m : type->methods) {
            taken.push_back(&m);
        }
        std::vector<std::string> pending(type->baseIds.begin(), type->baseIds.end());
        std::set<std::string> seen;
        for (std::size_t i = 0; i < pending.size(); ++i) {
            if (!seen.insert(pending[i]).second) {
                continue;
            }
            const classmodel::Type* base = classes.find(pending[i]);
            if (base == nullptr) {
                continue;
            }
            for (const classmodel::Method& m : base->methods) {
                if (!(m.isVirtual || m.isPure) || (!m.name.empty() && m.name[0] == '~')) {
                    continue;
                }
                bool done = false;
                for (const classmodel::Method* t : taken) {
                    done = done || sameSlot(*t, m);
                }
                if (done) {
                    continue;
                }
                taken.push_back(&m);
                out.emplace_back(m.id, base->name + "::" + m.signature + (m.isPure ? " = 0" : ""));
            }
            pending.insert(pending.end(), base->baseIds.begin(), base->baseIds.end());
        }
        return out;
    }

    std::string CppClassEditBackend::commentOf(const std::string& classId, const std::string& memberId, const EditContext& context) const
    {
        const classmodel::Type* type = context.classes != nullptr ? context.classes->find(classId) : nullptr;
        cg::MemberTarget target;
        if (type == nullptr || !context.textOf || !memberTarget(*type, memberId, std::string(), target)) {
            return std::string();
        }
        return cg::docCommentOf(context.textOf(wide(headerOf(*type))), target);
    }

    std::vector<EditCheck> CppClassEditBackend::checksFor(const MemberEditRequest& request, const EditContext& context) const
    {
        std::vector<EditCheck> checks;
        const classmodel::Type* type = context.classes != nullptr ? context.classes->find(request.classId) : nullptr;
        if (type == nullptr) {
            return checks;
        }
        Subject s;
        s.classId = type->id;
        s.className = type->name;
        s.qualifiedName = type->qualifiedName;
        s.header = headerOf(*type);
        s.memberId = request.memberId;
        if (!memberTarget(*type, request.memberId, sourceFileOf(*type, context), s.target)) {
            return checks;
        }
        s.isField = !s.target.isMethod;
        if (const classmodel::Field* f = fieldOf(*type, request.memberId)) {
            s.before = f->access;
        } else if (const classmodel::Method* m = methodOf(*type, request.memberId)) {
            s.before = m->access;
            const classmodel::Type* base = nullptr;
            if (const classmodel::Method* o = overriddenBy(*context.classes, *type, *m, &base)) {
                s.overridden = base->name + "::" + o->name;
                s.overriddenAccess = o->access;
            }
        }
        if (context.textOf) {
            s.fieldsBefore = cg::fieldOrder(context.textOf(wide(s.header)), s.target.owner);
        }
        switch (request.op) {
        case MemberEditRequest::Op::Access:
            checks.push_back([s](const EditCheckInput& input) { return accessCheck(s, input); });
            checks.push_back([s](const EditCheckInput& input) { return accessNotes(s, input); });
            if (s.isField && request.moveField) {
                checks.push_back([s](const EditCheckInput& input) { return layoutNote(s, input); });
            }
            break;
        case MemberEditRequest::Op::Move:
            if (s.isField) {
                checks.push_back([s](const EditCheckInput& input) { return layoutNote(s, input); });
            }
            break;
        case MemberEditRequest::Op::Toggle:
            if (request.toggle == MemberEditRequest::Toggle::Virtual && !request.on) {
                checks.push_back([s](const EditCheckInput& input) { return virtualNote(s, input); });
            }
            break;
        default:
            break;
        }
        return checks;
    }

    bool CppClassEditBackend::plan(const MemberEditRequest& request, const EditContext& context, ClassEdit& edit,
                                   std::string& error) const
    {
        const classmodel::Type* type = context.classes != nullptr ? context.classes->find(request.classId) : nullptr;
        if (type == nullptr) {
            error = "the class isn't in the class model yet";
            return false;
        }
        cg::MemberEditFiles files;
        files.headerPath = headerOf(*type);
        files.header = context.textOf(wide(files.headerPath));
        files.sourcePath = sourceFileOf(*type, context);
        if (!files.sourcePath.empty()) {
            files.source = context.textOf(wide(files.sourcePath));
        }
        const cg::ClassTarget owner = classTarget(*type);
        const cg::DefinitionPlace place = placeIn(*type, files.sourcePath);
        cg::MemberTarget member;
        const bool needsMember = request.op != MemberEditRequest::Op::AddField && request.op != MemberEditRequest::Op::AddMethod &&
                                 request.op != MemberEditRequest::Op::Override &&
                                 !(request.op == MemberEditRequest::Op::Implement && request.memberId.empty());
        if (needsMember) {
            if (!memberTarget(*type, request.memberId, files.sourcePath, member)) {
                error = "that member isn't in " + type->name + " any more";
                return false;
            }
            const std::string why = notEditable(*type, request.memberId);
            if (!why.empty()) {
                error = "'" + member.name + "' can't be edited here: " + why;
                return false;
            }
        }
        cg::MemberEditResult result;
        std::string label;
        switch (request.op) {
        case MemberEditRequest::Op::Access:
            result = cg::planChangeAccess(files, member, toCodegen(request.access), request.moveField);
            label = std::string(request.moveField ? "Move " : "Make ") + member.name + (request.moveField ? " to " : " ") +
                    word(request.access);
            break;
        case MemberEditRequest::Op::Move: {
            cg::MemberTarget anchor;
            if (!memberTarget(*type, request.anchorId, files.sourcePath, anchor)) {
                error = "the member to move next to isn't in " + type->name + " any more";
                return false;
            }
            result = cg::planMoveMember(files, member, anchor, request.after);
            label = "Move " + member.name + (request.after ? " after " : " before ") + anchor.name;
            break;
        }
        case MemberEditRequest::Op::Toggle:
            result = cg::planToggle(files, member, toCodegen(request.toggle), request.on, place);
            label = (request.toggle == MemberEditRequest::Toggle::Override ? (request.on ? "Mark " : "Unmark ")
                                                                            : std::string("Make ")) +
                    member.name + (request.on || request.toggle == MemberEditRequest::Toggle::Override ? " " : " not ") +
                    toggleName(request.toggle);
            break;
        case MemberEditRequest::Op::Initializer:
            result = cg::planInitializer(files, member, request.text);
            label = request.text.empty() ? "Remove " + member.name + "'s initializer" : "Set " + member.name + "'s initializer";
            break;
        case MemberEditRequest::Op::DocComment:
            result = cg::planDocComment(files, member, request.text);
            label = "Edit the comment on " + member.name;
            break;
        case MemberEditRequest::Op::AddField:
            result = cg::planAddField(files, owner, toCodegen(request.access), request.text);
            label = "Add field to " + type->name;
            break;
        case MemberEditRequest::Op::AddMethod:
            result = cg::planAddMethod(files, owner, toCodegen(request.access), request.text, place);
            label = "Add method to " + type->name;
            break;
        case MemberEditRequest::Op::Delete:
            result = cg::planDeleteMember(files, member);
            label = "Delete " + member.name;
            break;
        case MemberEditRequest::Op::Implement: {
            std::vector<cg::MemberTarget> methods;
            if (!request.memberId.empty()) {
                methods.push_back(member);
            } else {
                for (const classmodel::Method& m : type->methods) {
                    if (!m.definition && !m.isPure && m.origin == classmodel::Origin::Source) {
                        cg::MemberTarget t;
                        memberTarget(*type, m.id, files.sourcePath, t);
                        methods.push_back(t);
                    }
                }
            }
            if (methods.empty()) {
                error = type->name + " has no methods to implement";
                return false;
            }
            result = cg::planImplement(files, methods, place);
            label = methods.size() == 1 ? "Implement " + methods.front().name
                                        : "Implement " + std::to_string(methods.size()) + " methods of " + type->name;
            break;
        }
        case MemberEditRequest::Op::Override: {
            std::vector<cg::BaseMethod> bases;
            std::string firstName;
            for (const std::string& id : request.baseMethodIds) {
                for (const auto& entry : context.classes->types) {
                    const classmodel::Method* m = methodOf(*entry.second, id);
                    if (m == nullptr) {
                        continue;
                    }
                    cg::BaseMethod b;
                    cg::MemberTarget t;
                    memberTarget(*entry.second, id, std::string(), t);
                    b.declaration = cg::memberDeclaration(context.textOf(wide(headerOf(*entry.second))), t);
                    if (b.declaration.empty()) {
                        b.declaration = "virtual " + m->signature;
                    }
                    b.baseQualifier = entry.second->qualifiedName;
                    b.isPure = m->isPure;
                    b.access = toCodegen(m->access);
                    bases.push_back(b);
                    if (firstName.empty()) {
                        firstName = m->name;
                    }
                    break;
                }
            }
            if (bases.empty()) {
                error = "no base methods to override";
                return false;
            }
            result = cg::planOverride(files, owner, bases, place);
            label = bases.size() == 1 ? "Override " + firstName + " in " + type->name
                                      : "Override " + std::to_string(bases.size()) + " methods in " + type->name;
            break;
        }
        }
        if (!result.ok) {
            error = result.error;
            return false;
        }
        edit.label = label;
        edit.subjects = { request.memberId.empty() ? type->id : request.memberId };
        auto addFile = [&edit](const std::string& path, const std::string& before, const std::string& after) {
            const cg::TextReplacement r = cg::replacementBetween(before, after);
            ClassEditFile file;
            file.path = wide(path);
            file.edits.push_back(ByteEdit{ r.offset, r.length, r.text });
            edit.files.push_back(std::move(file));
        };
        if (result.headerChanged) {
            addFile(files.headerPath, files.header, result.header);
        }
        if (result.sourceChanged) {
            addFile(files.sourcePath, files.source, result.source);
        }
        if (edit.files.empty()) {
            error = "nothing to change";
            return false;
        }
        edit.ownChecks = checksFor(request, context);
        return true;
    }
}
